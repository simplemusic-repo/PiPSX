#!/usr/bin/env bash
# https.sh ROOTS.bin URL [cut after so many bytes] -- net/https.c with Mbed TLS and lwIP on Linux, from the real server
# to stdout. ROOTS.bin: kernel/net/roots.bin, or one more authority with it (scripts/make-roots.py) behind a proxy
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); N=$H/../../kernel/net; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
cp "$N/port/lwipopts.h" "$W/base.h"
cat > "$W/lwipopts.h" <<T
#include "base.h"
#undef LWIP_SINGLE_NETIF
#define LWIP_SINGLE_NETIF 0
#undef LWIP_HAVE_LOOPIF
#define LWIP_HAVE_LOOPIF 1
#undef LWIP_NETIF_LOOPBACK
#define LWIP_NETIF_LOOPBACK 1
#define LWIP_LOOPBACK_MAX_PBUFS 0
T
echo ".section .rodata; .global bm_roots; bm_roots: .incbin \"$1\"; .section .note.GNU-stack" > "$W/r.s"
M=$N/mbedtls; F="-O1 -g -w -DBM_NET_HOST_TEST -DRASPPI=4 -I$W -I$N -I$N/port -I$N/lwip/include -I$M -I$M/include -DMBEDTLS_CONFIG_FILE=<px_mbedtls_config.h> -fsanitize=address,undefined"
(echo '#include "lwip/dns.h"'; echo 'err_t test_dns(const char *, ip_addr_t *, dns_found_callback, void *);'
 sed 's/dns_gethostbyname(host/test_dns(host/; s/^#ifndef BM_HTTPS_HOST_TEST$/#if 1/; s/^#ifdef BM_HTTPS_HOST_TEST$/#if 1/' "$N/https.c") > "$W/h.c"
gcc $F -o "$W/t" "$H/https.c" "$W/h.c" "$W/r.s" "$M"/library/*.c "$N"/lwip/core/*.c "$N"/lwip/core/ipv4/*.c "$N"/lwip/netif/ethernet.c
"$W/t" "$2" ${3:-}
