ALAC decoder by David Hammerton (2005), as shipped in shairport
(https://github.com/abrasive/shairport). MIT-style licence, see the header of alac.c.

Altered for FireMirror Personal: alac_decode_frame refuses frames whose sample
count exceeds the configured maximum (prevents a buffer overflow on bad input).
