/*
 * Copyright (c) 2019 dsafa22, All Rights Reserved.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 */

#include "raop_rtp_mirror.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <netinet/tcp.h>

#include "raop.h"
#include "netutils.h"
#include "compat.h"
#include "logger.h"
#include "byteutils.h"
#include "mirror_buffer.h"
#include "stream.h"

#define MIRROR_MAX_PAYLOAD_SIZE (16 * 1024 * 1024)
static const unsigned char nal_start_code[4] = { 0x00, 0x00, 0x00, 0x01 };




struct raop_rtp_mirror_s {
    logger_t *logger;
    raop_callbacks_t callbacks;
    raop_ntp_t *ntp;

    /* Buffer to handle all resends */
    mirror_buffer_t *buffer;

    /* Remote address as sockaddr */
    struct sockaddr_storage remote_saddr;
    socklen_t remote_saddr_len;

    /* MUTEX LOCKED VARIABLES START */
    /* These variables only edited mutex locked */
    int running;
    int joined;

    int flush;
    thread_handle_t thread_mirror;
    mutex_handle_t run_mutex;

    /* MUTEX LOCKED VARIABLES END */
    int mirror_data_sock;

    unsigned short mirror_data_lport;
};

static int
raop_rtp_parse_remote(raop_rtp_mirror_t *raop_rtp_mirror, const unsigned char *remote, int remotelen)
{
    int ret;
    assert(raop_rtp_mirror);
    /* only the address family is used: the sender opens these connections */
    ret = netutils_make_address(remote, remotelen, 0, 0, &raop_rtp_mirror->remote_saddr);
    if (ret < 0) {
        return -1;
    }
    raop_rtp_mirror->remote_saddr_len = ret;
    return 0;
}

#define NO_FLUSH (-42)
raop_rtp_mirror_t *raop_rtp_mirror_init(logger_t *logger, raop_callbacks_t *callbacks, raop_ntp_t *ntp,
                                        const unsigned char *remote, int remotelen,
                                        const unsigned char *aeskey, const unsigned char *ecdh_secret)
{
    raop_rtp_mirror_t *raop_rtp_mirror;

    assert(logger);
    assert(callbacks);

    raop_rtp_mirror = calloc(1, sizeof(raop_rtp_mirror_t));
    if (!raop_rtp_mirror) {
        return NULL;
    }
    raop_rtp_mirror->logger = logger;
    raop_rtp_mirror->ntp = ntp;

    memcpy(&raop_rtp_mirror->callbacks, callbacks, sizeof(raop_callbacks_t));
    raop_rtp_mirror->buffer = mirror_buffer_init(logger, aeskey, ecdh_secret);
    if (!raop_rtp_mirror->buffer) {
        free(raop_rtp_mirror);
        return NULL;
    }
    if (raop_rtp_parse_remote(raop_rtp_mirror, remote, remotelen) < 0) {
        free(raop_rtp_mirror);
        return NULL;
    }
    raop_rtp_mirror->running = 0;
    raop_rtp_mirror->joined = 1;
    raop_rtp_mirror->flush = NO_FLUSH;

    MUTEX_CREATE(raop_rtp_mirror->run_mutex);
    return raop_rtp_mirror;
}

void
raop_rtp_init_mirror_aes(raop_rtp_mirror_t *raop_rtp_mirror, uint64_t streamConnectionID)
{
    mirror_buffer_init_aes(raop_rtp_mirror->buffer, streamConnectionID);
}

//#define DUMP_H264

#define RAOP_PACKET_LEN 32768
/*
 * H.265 codec packet: a "hvc1" sample entry whose hvcC box lists the VPS, SPS and PPS.
 * Writes them as Annex-B. Returns the length, or -1 if they are missing or do not fit.
 */
static int
hevc_config_to_annexb(const unsigned char *data, int len, unsigned char *out, int out_size)
{
    int pos = 8, out_len = 0;
    unsigned int found = 0;

    while (pos + 4 <= len && memcmp(data + pos, "hvcC", 4)) pos++;
    pos += 4 + 22;                         /* box type, fixed part of the record */
    if (pos >= len) return -1;
    int arrays = data[pos++];
    for (int i = 0; i < arrays; i++) {
        if (pos + 3 > len) return -1;
        int type = data[pos] & 0x3f;       /* 32 VPS, 33 SPS, 34 PPS */
        int count = (data[pos + 1] << 8) | data[pos + 2];
        pos += 3;
        for (int j = 0; j < count; j++) {
            if (pos + 2 > len) return -1;
            int size = (data[pos] << 8) | data[pos + 1];
            pos += 2;
            if (size == 0 || size > len - pos) return -1;
            if (type >= 32 && type <= 34) {
                if (size + 4 > out_size - out_len) return -1;
                memcpy(out + out_len, nal_start_code, 4);
                memcpy(out + out_len + 4, data + pos, size);
                out_len += size + 4;
                found |= 1u << (type - 32);
            }
            pos += size;
        }
    }
    return found == 7 ? out_len : -1;
}

/**
 * Mirror
 */
static THREAD_RETVAL
raop_rtp_mirror_thread(void *arg)
{
    raop_rtp_mirror_t *raop_rtp_mirror = arg;
    assert(raop_rtp_mirror);

    int stream_fd = -1;
    unsigned char packet[128];
    memset(packet, 0 , 128);
    unsigned char* payload = NULL;
    unsigned int readstart = 0;
    unsigned char sps_pps[4096];
    size_t sps_pps_len = 0;
    uint64_t sps_pps_timestamp = 0;
    bool h265 = false;
    bool logged_frame = false, logged_drop = false;
    int ret = 0;

#ifdef DUMP_H264
    // C decrypted
    FILE* file = fopen("/home/pi/Airplay.h264", "wb");
    // Encrypted source file
    FILE* file_source = fopen("/home/pi/Airplay.source", "wb");
    FILE* file_len = fopen("/home/pi/Airplay.len", "wb");
#endif

    while (1) {
        fd_set rfds;
        struct timeval tv;
        int nfds;
        MUTEX_LOCK(raop_rtp_mirror->run_mutex);
        if (!raop_rtp_mirror->running) {
            MUTEX_UNLOCK(raop_rtp_mirror->run_mutex);
            break;
        }
        MUTEX_UNLOCK(raop_rtp_mirror->run_mutex);

        /* Set timeout value to 5ms */
        tv.tv_sec = 0;
        tv.tv_usec = 5000;

        /* Get the correct nfds value and set rfds */
        FD_ZERO(&rfds);
        if (stream_fd == -1) {
            FD_SET(raop_rtp_mirror->mirror_data_sock, &rfds);
            nfds = raop_rtp_mirror->mirror_data_sock+1;
        } else {
            FD_SET(stream_fd, &rfds);
            nfds = stream_fd+1;
        }
        ret = select(nfds, &rfds, NULL, NULL, &tv);
        if (ret == 0) {
            /* Timeout happened */
            continue;
        } else if (ret == -1) {
            logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror error in select");
            break;
        }

        if (stream_fd == -1 && FD_ISSET(raop_rtp_mirror->mirror_data_sock, &rfds)) {
            struct sockaddr_storage saddr;
            socklen_t saddrlen;

            logger_log(raop_rtp_mirror->logger, LOGGER_INFO, "raop_rtp_mirror sender opened the video data connection");
            saddrlen = sizeof(saddr);
            stream_fd = accept(raop_rtp_mirror->mirror_data_sock, (struct sockaddr *)&saddr, &saddrlen);
            if (stream_fd == -1) {
                logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror error in accept %d %s", errno, strerror(errno));
                break;
            }

            // We're calling recv for a certain amount of data, so we need a timeout
            struct timeval tv;
            tv.tv_sec = 0;
            tv.tv_usec = 5000;
            if (setsockopt(stream_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
                logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror could not set stream socket timeout %d %s", errno, strerror(errno));
                break;
            }
            int option;
            option = 1;
            if (setsockopt(stream_fd, SOL_SOCKET, SO_KEEPALIVE, &option, sizeof(option)) < 0) {
                logger_log(raop_rtp_mirror->logger, LOGGER_WARNING, "raop_rtp_mirror could not set stream socket keepalive %d %s", errno, strerror(errno));
            }
            option = 60;
            if (setsockopt(stream_fd, SOL_TCP, TCP_KEEPIDLE, &option, sizeof(option)) < 0) {
                logger_log(raop_rtp_mirror->logger, LOGGER_WARNING, "raop_rtp_mirror could not set stream socket keepalive time %d %s", errno, strerror(errno));
            }
            option = 10;
            if (setsockopt(stream_fd, SOL_TCP, TCP_KEEPINTVL, &option, sizeof(option)) < 0) {
                logger_log(raop_rtp_mirror->logger, LOGGER_WARNING, "raop_rtp_mirror could not set stream socket keepalive interval %d %s", errno, strerror(errno));
            }
            option = 6;
            if (setsockopt(stream_fd, SOL_TCP, TCP_KEEPCNT, &option, sizeof(option)) < 0) {
                logger_log(raop_rtp_mirror->logger, LOGGER_WARNING, "raop_rtp_mirror could not set stream socket keepalive probes %d %s", errno, strerror(errno));
            }
            readstart = 0;
        }

        if (stream_fd != -1 && FD_ISSET(stream_fd, &rfds)) {

            // The first 128 bytes are some kind of header for the payload that follows
            ret = 1;
            while (payload == NULL && readstart < 128) {
                ret = recv(stream_fd, packet + readstart, 128 - readstart, 0);
                if (ret <= 0) break;
                readstart = readstart + ret;
            }

            if (payload == NULL && ret == 0) {
                logger_log(raop_rtp_mirror->logger, LOGGER_INFO, "raop_rtp_mirror tcp socket closed by client");
                FD_CLR(stream_fd, &rfds);
                closesocket(stream_fd);
                stream_fd = -1;
                readstart = 0;
                continue;
            } else if (payload == NULL && ret == -1) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue; // Timeouts can happen even if the connection is fine
                logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror error in header recv: %d", errno);
                break;
            }

            /* packet[0:3] is the payload size (little endian) */
            int payload_size = byteutils_get_int(packet, 0);

            if (payload == NULL) {
                /* payload_size comes straight from the client: refuse absurd values */
                if (payload_size < 0 || payload_size > MIRROR_MAX_PAYLOAD_SIZE) {
                    logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror invalid payload size %d, dropping stream", payload_size);
                    break;
                }
                payload = malloc(payload_size ? payload_size : 1);
                if (!payload) {
                    logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror out of memory");
                    break;
                }
                readstart = 0;
            }

            ret = 1;
            while ((int) readstart < payload_size) {
                // Payload data
                ret = recv(stream_fd, payload + readstart, payload_size - readstart, 0);
                if (ret <= 0) break;
                readstart = readstart + ret;
            }

            if (ret == 0) {
                logger_log(raop_rtp_mirror->logger, LOGGER_INFO, "raop_rtp_mirror tcp socket closed by client");
                break;
            } else if (ret == -1) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue; // Timeouts can happen even if the connection is fine
                logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror error in recv: %d", errno);
                break;
            }

            /* packet[4]: 0x00 encrypted video, 0x01 unencrypted SPS+PPS, 0x02/0x05 keep-alive / report */
            switch (packet[4]) {
            case 0x00: {
                // The video ntp time stamps don't include the SECONDS_FROM_1900_TO_1970
                uint64_t ntp_timestamp_raw = byteutils_get_long(packet, 8);
                uint64_t ntp_timestamp_remote = raop_ntp_timestamp_to_micro_seconds(ntp_timestamp_raw, false);

                if (sps_pps_len && ntp_timestamp_raw != sps_pps_timestamp) {
                    /* a SPS+PPS packet is always followed by the IDR frame with the same timestamp */
                    sps_pps_len = 0;
                }

                unsigned char *payload_out = malloc(payload_size + sps_pps_len + 1);
                if (!payload_out) break;
                if (sps_pps_len) memcpy(payload_out, sps_pps, sps_pps_len);
                unsigned char *payload_decrypted = payload_out + sps_pps_len;
                mirror_buffer_decrypt(raop_rtp_mirror->buffer, payload, payload_decrypted, payload_size);

                // AirPlay prepends NALs with their 4-byte size; replace it with an Annex-B start code
                bool valid = true;
                bool idr = sps_pps_len > 0;
                int pos = 0;
                while (pos < payload_size) {
                    if (pos + 4 > payload_size) { valid = false; break; }
                    int nc_len = byteutils_get_int_be(payload_decrypted, pos);
                    if (nc_len <= 0 || nc_len > payload_size - pos - 4) { valid = false; break; }
                    memcpy(payload_decrypted + pos, nal_start_code, 4);
                    pos += 4;
                    if (payload_decrypted[pos] & 0x80) { valid = false; break; }   /* forbidden_zero_bit */
                    if (h265) {
                        int type = (payload_decrypted[pos] >> 1) & 0x3f;
                        if (type >= 16 && type <= 23) idr = true;      /* IDR, CRA, BLA */
                    } else if ((payload_decrypted[pos] & 0x1f) == 5) {
                        idr = true;
                    }
                    pos += nc_len;
                }

                if (!valid) {
                    logger_log(raop_rtp_mirror->logger, logged_drop ? LOGGER_DEBUG : LOGGER_WARNING,
                               "raop_rtp_mirror dropping undecodable frame (%d bytes)", payload_size);
                    logged_drop = true;
                } else {
                    if (!logged_frame) {
                        logger_log(raop_rtp_mirror->logger, LOGGER_INFO, "raop_rtp_mirror first video frame (%d bytes, idr %d)", payload_size, idr);
                        logged_frame = true;
                    }
                    h264_decode_struct h264_data;
                    memset(&h264_data, 0, sizeof(h264_data));
                    h264_data.data_len = payload_size + sps_pps_len;
                    h264_data.data = payload_out;
                    h264_data.frame_type = 1;
                    h264_data.is_idr = idr;
                    h264_data.pts = ntp_timestamp_remote;
                    raop_rtp_mirror->callbacks.video_process(raop_rtp_mirror->callbacks.cls, raop_rtp_mirror->ntp, &h264_data);
                }
                sps_pps_len = 0;
                free(payload_out);
                break;
            }
            case 0x01: {
                /* SPS and PPS, not encrypted; sent at start and on every format change (rotation) */
                float width = byteutils_get_float(packet, 56);
                float height = byteutils_get_float(packet, 60);
                logger_log(raop_rtp_mirror->logger, LOGGER_INFO, "raop_rtp_mirror codec packet: %.0fx%.0f (option 0x%02x)",
                           width, height, packet[6]);

                if (payload_size == 0) {
                    logger_log(raop_rtp_mirror->logger, LOGGER_ERR,
                               "raop_rtp_mirror sender wants a codec that was not advertised: no picture");
                    break;
                }
                h265 = payload_size >= 8 && !memcmp(payload + 4, "hvc1", 4);
                logger_log(raop_rtp_mirror->logger, LOGGER_INFO, "raop_rtp_mirror codec is %s", h265 ? "H.265" : "H.264");
                if (h265) {
                    int len = hevc_config_to_annexb(payload, payload_size, sps_pps, sizeof(sps_pps));
                    if (len < 0) {
                        logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror bad H.265 codec packet (%d bytes)", payload_size);
                        sps_pps_len = 0;
                        break;
                    }
                    sps_pps_len = len;
                    goto deliver_config;
                }
                if (payload_size < 11) {
                    logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror SPS/PPS payload too short (%d)", payload_size);
                    break;
                }
                int sps_size = byteutils_get_short_be(payload, 6);
                if (sps_size <= 0 || sps_size + 11 > payload_size) {
                    logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror bad SPS size %d", sps_size);
                    break;
                }
                int pps_size = byteutils_get_short_be(payload, sps_size + 9);
                if (pps_size <= 0 || sps_size + 11 + pps_size > payload_size) {
                    logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror bad PPS size %d", pps_size);
                    break;
                }
                if ((size_t) (sps_size + pps_size + 8) > sizeof(sps_pps)) {
                    logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror SPS+PPS too large");
                    break;
                }
                unsigned char *ptr = sps_pps;
                memcpy(ptr, nal_start_code, 4); ptr += 4;
                memcpy(ptr, payload + 8, sps_size); ptr += sps_size;
                memcpy(ptr, nal_start_code, 4); ptr += 4;
                memcpy(ptr, payload + sps_size + 11, pps_size);
                sps_pps_len = sps_size + pps_size + 8;
            deliver_config:
                sps_pps_timestamp = byteutils_get_long(packet, 8);

                h264_decode_struct h264_data;
                memset(&h264_data, 0, sizeof(h264_data));
                h264_data.data_len = sps_pps_len;
                h264_data.data = sps_pps;
                h264_data.frame_type = 0;
                h264_data.width = (int) width;
                h264_data.height = (int) height;
                raop_rtp_mirror->callbacks.video_process(raop_rtp_mirror->callbacks.cls, raop_rtp_mirror->ntp, &h264_data);
                break;
            }
            default:
                /* 0x02 heartbeat, 0x05 streaming report: nothing to do */
                break;
            }

            free(payload);
            payload = NULL;
            memset(packet, 0, 128);
            readstart = 0;
        }
    }

    /* Close the stream file descriptor */
    if (stream_fd != -1) {
        closesocket(stream_fd);
    }

#ifdef DUMP_H264
        fclose(file);
    fclose(file_source);
    fclose(file_len);
#endif

    // Ensure running reflects the actual state
    MUTEX_LOCK(raop_rtp_mirror->run_mutex);
    raop_rtp_mirror->running = false;
    MUTEX_UNLOCK(raop_rtp_mirror->run_mutex);

    logger_log(raop_rtp_mirror->logger, LOGGER_DEBUG, "raop_rtp_mirror exiting TCP thread");

    return 0;
}

void
raop_rtp_start_mirror(raop_rtp_mirror_t *raop_rtp_mirror, int use_udp, unsigned short *mirror_data_lport)
{
    logger_log(raop_rtp_mirror->logger, LOGGER_INFO, "raop_rtp_mirror starting mirroring");
    int use_ipv6 = 0;

    assert(raop_rtp_mirror);

    MUTEX_LOCK(raop_rtp_mirror->run_mutex);
    if (raop_rtp_mirror->running || !raop_rtp_mirror->joined) {
        MUTEX_UNLOCK(raop_rtp_mirror->run_mutex);
        return;
    }

    if (raop_rtp_mirror->remote_saddr.ss_family == AF_INET6) {
        use_ipv6 = 1;
    }
    if (raop_rtp_init_mirror_sockets(raop_rtp_mirror, use_ipv6) < 0) {
        logger_log(raop_rtp_mirror->logger, LOGGER_ERR, "raop_rtp_mirror initializing sockets failed");
        MUTEX_UNLOCK(raop_rtp_mirror->run_mutex);
        return;
    }
    if (mirror_data_lport) *mirror_data_lport = raop_rtp_mirror->mirror_data_lport;

    /* Create the thread and initialize running values */
    raop_rtp_mirror->running = 1;
    raop_rtp_mirror->joined = 0;

    THREAD_CREATE(raop_rtp_mirror->thread_mirror, raop_rtp_mirror_thread, raop_rtp_mirror);
    MUTEX_UNLOCK(raop_rtp_mirror->run_mutex);
}

void raop_rtp_mirror_stop(raop_rtp_mirror_t *raop_rtp_mirror) {
    assert(raop_rtp_mirror);

    /* Nothing to do if the thread was never started or is already joined. A thread
     * that ended by itself (running == 0, joined == 0) must still be joined. */
    MUTEX_LOCK(raop_rtp_mirror->run_mutex);
    if (raop_rtp_mirror->joined) {
        MUTEX_UNLOCK(raop_rtp_mirror->run_mutex);
        return;
    }
    raop_rtp_mirror->running = 0;
    MUTEX_UNLOCK(raop_rtp_mirror->run_mutex);

    /* Join the thread before closing its socket: closing wakes its select(), and
     * FD_ISSET(-1) then aborts the whole process (fortified libc). */
    THREAD_JOIN(raop_rtp_mirror->thread_mirror);

    if (raop_rtp_mirror->mirror_data_sock != -1) {
        closesocket(raop_rtp_mirror->mirror_data_sock);
        raop_rtp_mirror->mirror_data_sock = -1;
    }

    /* Mark thread as joined */
    MUTEX_LOCK(raop_rtp_mirror->run_mutex);
    raop_rtp_mirror->joined = 1;
    MUTEX_UNLOCK(raop_rtp_mirror->run_mutex);
}

void raop_rtp_mirror_destroy(raop_rtp_mirror_t *raop_rtp_mirror) {
    if (raop_rtp_mirror) {
        raop_rtp_mirror_stop(raop_rtp_mirror);
        MUTEX_DESTROY(raop_rtp_mirror->run_mutex);
        mirror_buffer_destroy(raop_rtp_mirror->buffer);
        free(raop_rtp_mirror);
    }
}

static int
raop_rtp_init_mirror_sockets(raop_rtp_mirror_t *raop_rtp_mirror, int use_ipv6)
{
    int dsock = -1;
    unsigned short dport = 0;

    assert(raop_rtp_mirror);

    dsock = netutils_init_socket(&dport, use_ipv6, 0);
    if (dsock == -1) {
        goto sockets_cleanup;
    }

    /* Listen to the data socket if using TCP */
    if (listen(dsock, 1) < 0) {
        goto sockets_cleanup;
    }

    /* Set socket descriptors */
    raop_rtp_mirror->mirror_data_sock = dsock;

    /* Set port values */
    raop_rtp_mirror->mirror_data_lport = dport;
    return 0;

    sockets_cleanup:
    if (dsock != -1) closesocket(dsock);
    return -1;
}
