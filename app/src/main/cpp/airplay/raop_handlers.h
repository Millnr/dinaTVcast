/**
 *  Copyright (C) 2018  Juho Vähä-Herttua
 *  Copyright (C) 2019-2020  Florian Draschbacher (RPiPlay)
 *  Copyright (C) 2021-2025  F. Duncanh and contributors (UxPlay)
 *
 *  FireMirror Personal: ported from RPiPlay/UxPlay lib/raop_handlers.h.
 *  Changes: libplist replaced by bplist.c; persistent public key; audio
 *  codec (ct/spf) and controlPort read from SETUP; session callbacks;
 *  plist nodes freed; NULL Content-Type guarded.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 3 of the License, or
 *  (at your option) any later version.
 */

/* This file should be only included from raop.c as it defines static handler
 * functions and depends on raop internals */

#include "dnssdint.h"
#include "utils.h"
#include "bplist.h"
#include <ctype.h>
#include <stdlib.h>

typedef void (*raop_handler_t)(raop_conn_t *, http_request_t *,
                               http_response_t *, char **, int *);

/* What distinguishes one sender from another. No names, addresses or keys. */
static void
raop_log_sender(raop_conn_t *conn, plist_t setup)
{
    static const char *const keys[] = { "model", "osVersion", "sourceVersion", "timingProtocol" };
    char *val[4] = { NULL };
    uint8_t combined = 0, screen = 0;
    for (int i = 0; i < 4; i++) plist_get_string_val(plist_dict_get_item(setup, keys[i]), &val[i]);
    plist_get_bool_val(plist_dict_get_item(setup, "combinedGetInfoWithControlSetup"), &combined);
    plist_get_bool_val(plist_dict_get_item(setup, "isScreenMirroringSession"), &screen);
    logger_log(conn->raop->logger, LOGGER_INFO,
               "[rtsp] #%d SETUP session: model %s, OS %s, AirPlay %s, timing %s, screen %d, combinedGetInfo %d",
               conn->id, val[0] ? val[0] : "?", val[1] ? val[1] : "?", val[2] ? val[2] : "?", val[3] ? val[3] : "?",
               screen, combined);
    for (int i = 0; i < 4; i++) plist_mem_free(val[i]);
}

static plist_t
raop_audio_entry(uint64_t type, int latencies)
{
    plist_t node = plist_new_dict();
    plist_dict_set_item(node, "type", plist_new_uint(type));
    if (latencies) {
        plist_dict_set_item(node, "inputLatencyMicros", plist_new_uint(0));
        plist_dict_set_item(node, "audioType", plist_new_string("default"));
        plist_dict_set_item(node, "outputLatencyMicros", plist_new_uint(0));
    } else {
        plist_dict_set_item(node, "audioInputFormats", plist_new_uint(0x3fffffc));
        plist_dict_set_item(node, "audioOutputFormats", plist_new_uint(0x3fffffc));
    }
    return node;
}

static void
raop_handler_info(raop_conn_t *conn,
                  http_request_t *request, http_response_t *response,
                  char **response_data, int *response_datalen)
{
    raop_t *raop = conn->raop;
    assert(raop->dnssd);

    const char *content_type = http_request_get_header(request, "Content-Type");
    int add_txt_airplay = 0, add_txt_raop = 0;
    plist_t res_node = plist_new_dict();

    /* the initial GET /info request sends a bplist asking for "txtAirPlay" */
    if (content_type && strstr(content_type, "application/x-apple-binary-plist")) {
        int data_len = 0;
        const char *data = http_request_get_data(request, &data_len);
        plist_t req_root_node = NULL;
        plist_from_bin(data, data_len, &req_root_node);
        plist_t qualifier = plist_dict_get_item(req_root_node, "qualifier");
        if (PLIST_IS_ARRAY(qualifier)) {
            char *q = NULL;
            plist_get_string_val(plist_array_get_item(qualifier, 0), &q);
            if (q) {
                if (!strcmp(q, "txtAirPlay")) add_txt_airplay = 1;
                else if (!strcmp(q, "txtRAOP")) add_txt_raop = 1;
                plist_mem_free(q);
            }
        }
        plist_free(req_root_node);
    }

    int len = 0;
    if (add_txt_airplay) {
        const char *txt = dnssd_get_airplay_txt(raop->dnssd, &len);
        plist_dict_set_item(res_node, "txtAirPlay", plist_new_data(txt, len));
    }
    if (add_txt_raop) {
        const char *txt = dnssd_get_raop_txt(raop->dnssd, &len);
        plist_dict_set_item(res_node, "txtRAOP", plist_new_data(txt, len));
    }

    if (!content_type) {
        int hw_addr_raw_len = 0;
        const char *hw_addr_raw = dnssd_get_hw_addr(raop->dnssd, &hw_addr_raw_len);
        char *hw_addr = calloc(1, 3 * hw_addr_raw_len);
        utils_hwaddr_airplay(hw_addr, 3 * hw_addr_raw_len, hw_addr_raw, hw_addr_raw_len);
        plist_dict_set_item(res_node, "deviceID", plist_new_string(hw_addr));
        plist_dict_set_item(res_node, "macAddress", plist_new_string(hw_addr));
        free(hw_addr);

        unsigned char pk[ED25519_KEY_SIZE];
        pairing_get_public_key(raop->pairing, pk);
        plist_dict_set_item(res_node, "pk", plist_new_data((const char *) pk, sizeof(pk)));

        plist_dict_set_item(res_node, "features", plist_new_uint(dnssd_get_airplay_features(raop->dnssd)));

        int name_len = 0;
        const char *name = dnssd_get_name(raop->dnssd, &name_len);
        plist_dict_set_item(res_node, "name", plist_new_string(name));
        plist_dict_set_item(res_node, "pi", plist_new_string(AIRPLAY_PI));
        plist_dict_set_item(res_node, "vv", plist_new_uint(strtol(AIRPLAY_VV, NULL, 10)));
        plist_dict_set_item(res_node, "statusFlags", plist_new_uint(68));
        plist_dict_set_item(res_node, "keepAliveLowPower", plist_new_bool(1));
        plist_dict_set_item(res_node, "sourceVersion", plist_new_string(GLOBAL_VERSION));
        plist_dict_set_item(res_node, "keepAliveSendStatsAsBody", plist_new_bool(1));
        plist_dict_set_item(res_node, "model", plist_new_string(GLOBAL_MODEL));
        plist_dict_set_item(res_node, "initialVolume", plist_new_real(0.0));

        plist_t latencies = plist_new_array();
        plist_array_append_item(latencies, raop_audio_entry(100, 1));
        plist_array_append_item(latencies, raop_audio_entry(101, 1));
        plist_dict_set_item(res_node, "audioLatencies", latencies);

        plist_t formats = plist_new_array();
        plist_array_append_item(formats, raop_audio_entry(100, 0));
        plist_array_append_item(formats, raop_audio_entry(101, 0));
        plist_dict_set_item(res_node, "audioFormats", formats);

        plist_t displays = plist_new_array();
        plist_t display = plist_new_dict();
        plist_dict_set_item(display, "uuid", plist_new_string(AIRPLAY_DISPLAY_UUID));
        plist_dict_set_item(display, "widthPhysical", plist_new_uint(0));
        plist_dict_set_item(display, "heightPhysical", plist_new_uint(0));
        plist_dict_set_item(display, "width", plist_new_uint(AIRPLAY_DISPLAY_WIDTH));
        plist_dict_set_item(display, "height", plist_new_uint(AIRPLAY_DISPLAY_HEIGHT));
        plist_dict_set_item(display, "widthPixels", plist_new_uint(AIRPLAY_DISPLAY_WIDTH));
        plist_dict_set_item(display, "heightPixels", plist_new_uint(AIRPLAY_DISPLAY_HEIGHT));
        plist_dict_set_item(display, "rotation", plist_new_bool(0));
        plist_dict_set_item(display, "refreshRate", plist_new_real(1.0 / AIRPLAY_DISPLAY_FPS));
        plist_dict_set_item(display, "maxFPS", plist_new_uint(AIRPLAY_DISPLAY_FPS));
        plist_dict_set_item(display, "overscanned", plist_new_bool(0));
        plist_dict_set_item(display, "features", plist_new_uint(14));
        plist_array_append_item(displays, display);
        plist_dict_set_item(res_node, "displays", displays);
    }

    uint32_t out_len = 0;
    plist_to_bin(res_node, response_data, &out_len);
    *response_datalen = (int) out_len;
    plist_free(res_node);
    logger_log(raop->logger, LOGGER_DEBUG, "GET /info response: %d bytes", *response_datalen);
    http_response_add_header(response, "Content-Type", "application/x-apple-binary-plist");
}

static void
raop_handler_pairsetup(raop_conn_t *conn,
                       http_request_t *request, http_response_t *response,
                       char **response_data, int *response_datalen)
{
    unsigned char public_key[ED25519_KEY_SIZE];
    const char *data;
    int datalen;

    data = http_request_get_data(request, &datalen);
    if (datalen != 32) {
        logger_log(conn->raop->logger, LOGGER_ERR, "[pair] Invalid pair-setup data");
        return;
    }

    pairing_get_public_key(conn->raop->pairing, public_key);
    pairing_session_set_setup_status(conn->pairing);

    *response_data = malloc(sizeof(public_key));
    if (*response_data) {
        http_response_add_header(response, "Content-Type", "application/octet-stream");
        memcpy(*response_data, public_key, sizeof(public_key));
        *response_datalen = sizeof(public_key);
    }
    logger_log(conn->raop->logger, LOGGER_INFO, "[pair] pair-setup done");
}

static void
raop_handler_pairverify(raop_conn_t *conn,
                        http_request_t *request, http_response_t *response,
                        char **response_data, int *response_datalen)
{
    if (pairing_session_check_handshake_status(conn->pairing)) {
        int len = 0;
        const char *body = http_request_get_data(request, &len);
        if (len > 0 && body[0] == 1) {
            logger_log(conn->raop->logger, LOGGER_WARNING, "[pair] pair-verify without a pair-setup before it: empty answer");
        }
        return;
    }
    unsigned char public_key[X25519_KEY_SIZE];
    unsigned char signature[PAIRING_SIG_SIZE];
    const unsigned char *data;
    int datalen;

    data = (unsigned char *) http_request_get_data(request, &datalen);
    if (datalen < 4) {
        logger_log(conn->raop->logger, LOGGER_ERR, "[pair] Invalid pair-verify data");
        return;
    }
    switch (data[0]) {
        case 1:
            if (datalen != 4 + X25519_KEY_SIZE + X25519_KEY_SIZE) {
                logger_log(conn->raop->logger, LOGGER_ERR, "[pair] Invalid pair-verify data");
                return;
            }
            /* We can fall through these errors, the result will just be garbage... */
            if (pairing_session_handshake(conn->pairing, data + 4, data + 4 + X25519_KEY_SIZE)) {
                logger_log(conn->raop->logger, LOGGER_ERR, "[pair] Error initializing pair-verify handshake");
            }
            if (pairing_session_get_public_key(conn->pairing, public_key)) {
                logger_log(conn->raop->logger, LOGGER_ERR, "[pair] Error getting ECDH public key");
            }
            if (pairing_session_get_signature(conn->pairing, signature)) {
                logger_log(conn->raop->logger, LOGGER_ERR, "[pair] Error getting ED25519 signature");
            }
            *response_data = malloc(sizeof(public_key) + sizeof(signature));
            if (*response_data) {
                http_response_add_header(response, "Content-Type", "application/octet-stream");
                memcpy(*response_data, public_key, sizeof(public_key));
                memcpy(*response_data + sizeof(public_key), signature, sizeof(signature));
                *response_datalen = sizeof(public_key) + sizeof(signature);
            }
            break;
        case 0:
            if (datalen != 4 + PAIRING_SIG_SIZE) {
                logger_log(conn->raop->logger, LOGGER_ERR, "[pair] Invalid pair-verify data");
                return;
            }

            if (pairing_session_finish(conn->pairing, data + 4)) {
                logger_log(conn->raop->logger, LOGGER_ERR, "[pair] Incorrect pair-verify signature");
                http_response_set_disconnect(response, 1);
                return;
            }
            logger_log(conn->raop->logger, LOGGER_INFO, "[pair] pair-verify succeeded");
            http_response_add_header(response, "Content-Type", "application/octet-stream");
            break;
    }
}

static void
raop_handler_fpsetup(raop_conn_t *conn,
                     http_request_t *request, http_response_t *response,
                     char **response_data, int *response_datalen)
{
    const unsigned char *data;
    int datalen;

    data = (unsigned char *) http_request_get_data(request, &datalen);
    if (datalen == 16) {
        *response_data = malloc(142);
        if (*response_data) {
            http_response_add_header(response, "Content-Type", "application/octet-stream");
            if (!fairplay_setup(conn->fairplay, data, (unsigned char *) *response_data)) {
                *response_datalen = 142;
            } else {
                free(*response_data);
                *response_data = NULL;
            }
        }
    } else if (datalen == 164) {
        *response_data = malloc(32);
        if (*response_data) {
            http_response_add_header(response, "Content-Type", "application/octet-stream");
            if (!fairplay_handshake(conn->fairplay, data, (unsigned char *) *response_data)) {
                *response_datalen = 32;
                logger_log(conn->raop->logger, LOGGER_INFO, "[fairplay] fp-setup handshake done");
            } else {
                free(*response_data);
                *response_data = NULL;
            }
        }
    } else {
        logger_log(conn->raop->logger, LOGGER_ERR, "[fairplay] Invalid fp-setup data length %d", datalen);
        return;
    }
    if (!*response_data) {
        logger_log(conn->raop->logger, LOGGER_ERR, "[fairplay] fp-setup refused: version %d, mode %d", data[4],
                   data[datalen == 16 ? 14 : 12]);
    }
}

static void
raop_handler_options(raop_conn_t *conn,
                     http_request_t *request, http_response_t *response,
                     char **response_data, int *response_datalen)
{
    http_response_add_header(response, "Public", "SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER");
}

static void
raop_handler_setup(raop_conn_t *conn,
                   http_request_t *request, http_response_t *response,
                   char **response_data, int *response_datalen)
{
    const char *transport;
    int use_udp;
    const char *dacp_id;
    const char *active_remote_header;

    const char *data;
    int data_len;

    data = http_request_get_data(request, &data_len);

    dacp_id = http_request_get_header(request, "DACP-ID");
    active_remote_header = http_request_get_header(request, "Active-Remote");

    transport = http_request_get_header(request, "Transport");
    if (transport) {
        logger_log(conn->raop->logger, LOGGER_DEBUG, "Transport: %s", transport);
        use_udp = strncmp(transport, "RTP/AVP/TCP", 11);
    } else {
        use_udp = 0;
    }

    plist_t req_root_node = NULL;
    plist_from_bin(data, data_len, &req_root_node);
    if (!req_root_node) {
        logger_log(conn->raop->logger, LOGGER_ERR, "[rtsp] SETUP without a valid bplist body");
        http_response_set_disconnect(response, 1);
        return;
    }
    plist_t req_streams_node = plist_dict_get_item(req_root_node, "streams");
    plist_t req_eiv_node = plist_dict_get_item(req_root_node, "eiv");
    plist_t req_ekey_node = plist_dict_get_item(req_root_node, "ekey");

    plist_t res_root_node = plist_new_dict();

    if (PLIST_IS_DATA(req_eiv_node) && PLIST_IS_DATA(req_ekey_node)) {
        /* The first SETUP call that initializes keys and timing */
        unsigned char aesiv[16];
        unsigned char aeskey[16];
        raop_log_sender(conn, req_root_node);

        char *eiv = NULL;
        uint64_t eiv_len = 0;
        plist_get_data_val(req_eiv_node, &eiv, &eiv_len);
        char *ekey = NULL;
        uint64_t ekey_len = 0;
        plist_get_data_val(req_ekey_node, &ekey, &ekey_len);
        if (eiv_len != 16 || ekey_len != 72) {
            logger_log(conn->raop->logger, LOGGER_ERR, "[rtsp] SETUP: bad eiv (%llu) / ekey (%llu) length",
                       (unsigned long long) eiv_len, (unsigned long long) ekey_len);
            plist_mem_free(eiv);
            plist_mem_free(ekey);
            plist_free(req_root_node);
            plist_free(res_root_node);
            http_response_set_disconnect(response, 1);
            return;
        }
        memcpy(aesiv, eiv, 16);

        /* ekey is 72 bytes, aeskey is 16 bytes */
        int ret = fairplay_decrypt(conn->fairplay, (unsigned char *) ekey, aeskey);
        logger_log(conn->raop->logger, LOGGER_DEBUG, "[fairplay] fairplay_decrypt ret = %d", ret);
        plist_mem_free(eiv);
        plist_mem_free(ekey);
        unsigned char ecdh_secret[X25519_KEY_SIZE];
        pairing_get_ecdh_secret_key(conn->pairing, ecdh_secret);

        uint64_t timing_rport = 0;
        plist_get_uint_val(plist_dict_get_item(req_root_node, "timingPort"), &timing_rport);
        logger_log(conn->raop->logger, LOGGER_DEBUG, "timing_rport = %llu", (unsigned long long) timing_rport);

        /* a new session on this connection replaces any previous one */
        /* One session at a time, and the newest sender wins: end any session another
         * connection still holds (active, or stale because its sender disappeared).
         * Its stop callbacks run here, before this session's start callbacks. */
        int ended = httpd_remove_others(conn->raop->httpd, conn, conn_has_session);
        if (ended) {
            logger_log(conn->raop->logger, LOGGER_INFO, "[rtsp] #%d takes over, %d older session(s) ended", conn->id, ended);
        }

        if (conn->raop_rtp_mirror) {
            raop_rtp_mirror_destroy(conn->raop_rtp_mirror);
            conn->raop_rtp_mirror = NULL;
        }
        if (conn->raop_rtp) {
            raop_rtp_destroy(conn->raop_rtp);
            conn->raop_rtp = NULL;
        }
        if (conn->raop_ntp) {
            raop_ntp_destroy(conn->raop_ntp);
            conn->raop_ntp = NULL;
        }

        unsigned short timing_lport = 0;
        conn->raop_ntp = raop_ntp_init(conn->raop->logger, conn->remote, conn->remotelen, conn->remote_scope, (unsigned short) timing_rport);
        raop_ntp_start(conn->raop_ntp, &timing_lport);

        conn->raop_rtp = raop_rtp_init(conn->raop->logger, &conn->raop->callbacks, conn->raop_ntp, conn->remote, conn->remotelen, aeskey, aesiv, ecdh_secret);
        conn->raop_rtp_mirror = raop_rtp_mirror_init(conn->raop->logger, &conn->raop->callbacks, conn->raop_ntp, conn->remote, conn->remotelen, aeskey, ecdh_secret);

        if (dacp_id && active_remote_header && conn->raop_rtp) {
            raop_rtp_remote_control_id(conn->raop_rtp, dacp_id, active_remote_header);
        }

        plist_dict_set_item(res_root_node, "timingPort", plist_new_uint(timing_lport));
        plist_dict_set_item(res_root_node, "eventPort", plist_new_uint(conn->raop->port));
        logger_log(conn->raop->logger, LOGGER_DEBUG, "eport = %d, tport = %d", conn->raop->port, timing_lport);
    }

    if (PLIST_IS_ARRAY(req_streams_node)) {
        plist_t res_streams_node = plist_new_array();

        uint32_t count = plist_array_get_size(req_streams_node);
        for (uint32_t i = 0; i < count; i++) {
            plist_t req_stream_node = plist_array_get_item(req_streams_node, i);
            uint64_t type = 0;
            plist_get_uint_val(plist_dict_get_item(req_stream_node, "type"), &type);
            logger_log(conn->raop->logger, LOGGER_DEBUG, "[rtsp] SETUP stream type = %llu", (unsigned long long) type);

            switch (type) {
                case 110: {
                    /* Screen mirroring (H.264) */
                    unsigned short dport = 0;
                    uint64_t stream_connection_id = 0;
                    plist_get_uint_val(plist_dict_get_item(req_stream_node, "streamConnectionID"), &stream_connection_id);
                    logger_log(conn->raop->logger, LOGGER_DEBUG, "[mirror] streamConnectionID = %llu", (unsigned long long) stream_connection_id);

                    if (conn->raop_rtp_mirror) {
                        raop_rtp_init_mirror_aes(conn->raop_rtp_mirror, stream_connection_id);
                        raop_rtp_start_mirror(conn->raop_rtp_mirror, use_udp, &dport);
                        logger_log(conn->raop->logger, LOGGER_INFO, "[mirror] SETUP: mirroring stream on TCP port %d", dport);
                        if (!conn->mirror_active) {
                            conn->mirror_active = 1;
                            if (conn->raop->callbacks.mirror_start) conn->raop->callbacks.mirror_start(conn->raop->callbacks.cls);
                        }
                    } else {
                        logger_log(conn->raop->logger, LOGGER_ERR, "[mirror] Mirroring not initialized at SETUP, playing will fail!");
                        http_response_set_disconnect(response, 1);
                    }

                    plist_t res_stream_node = plist_new_dict();
                    plist_dict_set_item(res_stream_node, "dataPort", plist_new_uint(dport));
                    plist_dict_set_item(res_stream_node, "type", plist_new_uint(110));
                    plist_array_append_item(res_streams_node, res_stream_node);
                    break;
                }
                case 96: {
                    /* Audio (RAOP realtime): ct 2 = ALAC, 8 = AAC-ELD */
                    unsigned short cport = 0, dport = 0;
                    uint64_t ct = 0, spf = 0, remote_cport = 0;
                    plist_get_uint_val(plist_dict_get_item(req_stream_node, "ct"), &ct);
                    plist_get_uint_val(plist_dict_get_item(req_stream_node, "spf"), &spf);
                    plist_get_uint_val(plist_dict_get_item(req_stream_node, "controlPort"), &remote_cport);
                    logger_log(conn->raop->logger, LOGGER_INFO, "[rtsp] SETUP: audio stream ct = %llu spf = %llu",
                               (unsigned long long) ct, (unsigned long long) spf);

                    if (conn->raop_rtp) {
                        if (conn->raop->callbacks.audio_start) {
                            conn->raop->callbacks.audio_start(conn->raop->callbacks.cls, (int) ct, (int) spf);
                        }
                        conn->audio_active = 1;
                        raop_rtp_start_audio(conn->raop_rtp, use_udp, (unsigned short) remote_cport, &cport, &dport);
                        logger_log(conn->raop->logger, LOGGER_INFO, "[rtsp] SETUP: audio on UDP data port %d, control port %d", dport, cport);
                    } else {
                        logger_log(conn->raop->logger, LOGGER_ERR, "RAOP not initialized at SETUP, playing will fail!");
                        http_response_set_disconnect(response, 1);
                    }

                    plist_t res_stream_node = plist_new_dict();
                    plist_dict_set_item(res_stream_node, "dataPort", plist_new_uint(dport));
                    plist_dict_set_item(res_stream_node, "controlPort", plist_new_uint(cport));
                    plist_dict_set_item(res_stream_node, "type", plist_new_uint(96));
                    plist_array_append_item(res_streams_node, res_stream_node);
                    break;
                }
                default:
                    logger_log(conn->raop->logger, LOGGER_ERR, "[rtsp] SETUP tries to setup stream of unknown type %llu", (unsigned long long) type);
                    http_response_set_disconnect(response, 1);
                    break;
            }
        }

        plist_dict_set_item(res_root_node, "streams", res_streams_node);
    }

    uint32_t out_len = 0;
    plist_to_bin(res_root_node, response_data, &out_len);
    *response_datalen = (int) out_len;
    plist_free(res_root_node);
    plist_free(req_root_node);
    http_response_add_header(response, "Content-Type", "application/x-apple-binary-plist");
}

static void
raop_handler_get_parameter(raop_conn_t *conn,
                           http_request_t *request, http_response_t *response,
                           char **response_data, int *response_datalen)
{
    const char *content_type;
    const char *data;
    int datalen;

    content_type = http_request_get_header(request, "Content-Type");
    data = http_request_get_data(request, &datalen);
    if (content_type && data && !strcmp(content_type, "text/parameters")) {
        const char *current = data;

        while (current && (datalen - (current - data) > 0)) {
            const char *next;

            /* This is a bit ugly, but seems to be how airport works too */
            if ((datalen - (current - data) >= 8) && !strncmp(current, "volume\r\n", 8)) {
                const char volume[] = "volume: 0.0\r\n";

                http_response_add_header(response, "Content-Type", "text/parameters");
                *response_data = strdup(volume);
                if (*response_data) {
                    *response_datalen = strlen(*response_data);
                }
                return;
            }

            for (next = current ; (datalen - (next - data) > 0) ; ++next)
                if (*next == '\r')
                    break;

            if ((datalen - (next - data) >= 2) && !strncmp(next, "\r\n", 2)) {
                if ((next - current) > 0) {
                    logger_log(conn->raop->logger, LOGGER_WARNING,
                               "Found an unknown parameter: %.*s", (int) (next - current), current);
                }
                current = next + 2;
            } else {
                current = NULL;
            }
        }
    }
}

static void
raop_handler_set_parameter(raop_conn_t *conn,
                           http_request_t *request, http_response_t *response,
                           char **response_data, int *response_datalen)
{
    const char *content_type;
    const char *data;
    int datalen;

    content_type = http_request_get_header(request, "Content-Type");
    data = http_request_get_data(request, &datalen);
    if (!content_type || !data) {
        return;
    }
    if (!strcmp(content_type, "text/parameters")) {
        char *datastr;
        datastr = calloc(1, datalen+1);
        if (datastr && conn->raop_rtp) {
            memcpy(datastr, data, datalen);
            if ((datalen >= 8) && !strncmp(datastr, "volume: ", 8)) {
                float vol = 0.0;
                sscanf(datastr+8, "%f", &vol);
                raop_rtp_set_volume(conn->raop_rtp, vol);
            } else if ((datalen >= 10) && !strncmp(datastr, "progress: ", 10)) {
                unsigned int start = 0, curr = 0, end = 0;
                sscanf(datastr+10, "%u/%u/%u", &start, &curr, &end);
                raop_rtp_set_progress(conn->raop_rtp, start, curr, end);
            }
        } else if (!conn->raop_rtp) {
            logger_log(conn->raop->logger, LOGGER_WARNING, "RAOP not initialized at SET_PARAMETER");
        }
        free(datastr);
    } else if (!strcmp(content_type, "image/jpeg") || !strcmp(content_type, "image/png")) {
        if (conn->raop_rtp) {
            raop_rtp_set_coverart(conn->raop_rtp, data, datalen);
        }
    } else if (!strcmp(content_type, "application/x-dmap-tagged")) {
        if (conn->raop_rtp) {
            raop_rtp_set_metadata(conn->raop_rtp, data, datalen);
        }
    }
}

static void
raop_handler_feedback(raop_conn_t *conn,
                      http_request_t *request, http_response_t *response,
                      char **response_data, int *response_datalen)
{
    logger_log(conn->raop->logger, LOGGER_DEBUG, "raop_handler_feedback");
}

static void
raop_handler_record(raop_conn_t *conn,
                    http_request_t *request, http_response_t *response,
                    char **response_data, int *response_datalen)
{
    logger_log(conn->raop->logger, LOGGER_INFO, "[rtsp] RECORD");
    http_response_add_header(response, "Audio-Latency", "11025");
    http_response_add_header(response, "Audio-Jack-Status", "connected; type=analog");
}
