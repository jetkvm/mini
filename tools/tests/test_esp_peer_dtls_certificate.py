#!/usr/bin/env python3
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'third_party/esp_peer/src'


def function(text: str, signature: str) -> str:
    start = text.index(signature)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TAG "DTLS"
#define ESP_LOGE(tag, ...) ((void)(tag))
#define DTLS_CERT_PEM_BUF_SIZE 64
#define media_lib_malloc malloc
#define media_lib_free free
#define MBEDTLS_X509_CRT_VERSION_3 3
#define MBEDTLS_MD_SHA256 6
#define MBEDTLS_PK_ECKEY 2
#define MBEDTLS_ECP_DP_SECP256R1 3
#define PSA_SUCCESS 0
#define PSA_ERROR_BAD_STATE -137
#define PSA_KEY_ATTRIBUTES_INIT 0
#define PSA_KEY_TYPE_ECC_KEY_PAIR(family) (family)
#define PSA_ECC_FAMILY_SECP_R1 0x12
#define MBEDTLS_PK_ALG_ECDSA(hash) (hash)
#define PSA_ALG_ANY_HASH 0x020000ff
#define PSA_KEY_USAGE_SIGN_HASH 0x1000
#define PSA_KEY_USAGE_VERIFY_HASH 0x2000
#define PSA_KEY_USAGE_EXPORT 0x1
typedef int psa_status_t;
typedef int psa_key_attributes_t;
typedef int mbedtls_svc_key_id_t;
typedef struct { int seeded; } mbedtls_ctr_drbg_context;
typedef struct { int set; } mbedtls_pk_context;
typedef struct { int parsed; } mbedtls_x509_crt;
typedef struct { char subject[64], issuer[64]; unsigned char serial[32]; size_t serial_len; } mbedtls_x509write_cert;
typedef struct {
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_pk_context pkey;
    mbedtls_x509_crt cert;
    mbedtls_svc_key_id_t psa_key_id;
} dtls_srtp_t;

static const char *mode;
static uint32_t state;
static mbedtls_x509write_cert written;

static int mbedtls_ctr_drbg_random(void *ctx, unsigned char *out, size_t len)
{
    assert(((mbedtls_ctr_drbg_context *)ctx)->seeded);
    if (!strcmp(mode, "fail")) return -0x34;
    for (size_t i = 0; i < len; i++) {
        state = state * 1103515245u + 12345u;
        out[i] = !strcmp(mode, "zero") ? 0x00 : !strcmp(mode, "ones") ? 0xff : (unsigned char)(state >> 16);
    }
    return 0;
}
static inline int dtls_srtp_entropy_func(void *ctx, unsigned char *buf, size_t len) { (void)ctx; (void)buf; (void)len; return 0; }
static inline int mbedtls_ctr_drbg_seed(mbedtls_ctr_drbg_context *ctx, int (*entropy)(void *, unsigned char *, size_t),
                                        void *p, const unsigned char *custom, size_t len)
{ (void)entropy; (void)p; (void)custom; (void)len; ctx->seeded = 1; return 0; }
static inline void mbedtls_x509write_crt_init(mbedtls_x509write_cert *crt) { memset(crt, 0, sizeof(*crt)); }
static inline void mbedtls_x509write_crt_free(mbedtls_x509write_cert *crt) { (void)crt; }
static inline void mbedtls_x509write_crt_set_version(mbedtls_x509write_cert *crt, int v) { (void)crt; (void)v; }
static inline void mbedtls_x509write_crt_set_md_alg(mbedtls_x509write_cert *crt, int md) { (void)crt; (void)md; }
static inline int mbedtls_x509write_crt_set_subject_name(mbedtls_x509write_cert *crt, const char *name)
{ snprintf(crt->subject, sizeof(crt->subject), "%s", name); return 0; }
static inline int mbedtls_x509write_crt_set_issuer_name(mbedtls_x509write_cert *crt, const char *name)
{ snprintf(crt->issuer, sizeof(crt->issuer), "%s", name); return 0; }
static inline int mbedtls_x509write_crt_set_serial_raw(mbedtls_x509write_cert *crt, unsigned char *serial, size_t len)
{ assert(len <= sizeof(crt->serial)); memcpy(crt->serial, serial, len); crt->serial_len = len; return 0; }
static inline int mbedtls_x509write_crt_set_validity(mbedtls_x509write_cert *crt, const char *from, const char *to)
{ (void)crt; (void)from; (void)to; return 0; }
static inline void mbedtls_x509write_crt_set_subject_key(mbedtls_x509write_cert *crt, mbedtls_pk_context *key) { (void)crt; assert(key->set); }
static inline void mbedtls_x509write_crt_set_issuer_key(mbedtls_x509write_cert *crt, mbedtls_pk_context *key) { (void)crt; assert(key->set); }
#if V6
static inline int mbedtls_x509write_crt_pem(mbedtls_x509write_cert *crt, unsigned char *buf, size_t size)
#else
static inline int mbedtls_x509write_crt_pem(mbedtls_x509write_cert *crt, unsigned char *buf, size_t size,
                                            int (*rng)(void *, unsigned char *, size_t), void *p)
#endif
{
#if !V6
    (void)rng; (void)p;
#endif
    (void)buf; (void)size; written = *crt; return 0;
}
static inline int mbedtls_x509_crt_parse(mbedtls_x509_crt *crt, const unsigned char *buf, size_t size)
{ (void)buf; (void)size; crt->parsed = 1; return 0; }
static inline const void *mbedtls_pk_info_from_type(int type) { (void)type; return "info"; }
static inline int mbedtls_pk_setup(mbedtls_pk_context *pk, const void *info) { (void)info; pk->set = 1; return 0; }
static inline void *mbedtls_pk_ec(mbedtls_pk_context pk) { (void)pk; return NULL; }
static inline int mbedtls_ecp_gen_key(int curve, void *key, int (*rng)(void *, unsigned char *, size_t), void *p)
{ (void)curve; (void)key; (void)rng; (void)p; return 0; }
static inline psa_status_t psa_crypto_init(void) { return PSA_SUCCESS; }
static inline void psa_set_key_type(psa_key_attributes_t *a, int v) { (void)a; (void)v; }
static inline void psa_set_key_bits(psa_key_attributes_t *a, int v) { (void)a; (void)v; }
static inline void psa_set_key_algorithm(psa_key_attributes_t *a, int v) { (void)a; (void)v; }
static inline void psa_set_key_usage_flags(psa_key_attributes_t *a, int v) { (void)a; (void)v; }
static inline void psa_reset_key_attributes(psa_key_attributes_t *a) { (void)a; }
static inline psa_status_t psa_generate_key(const psa_key_attributes_t *a, mbedtls_svc_key_id_t *key) { (void)a; *key = 1; return PSA_SUCCESS; }
static inline int mbedtls_pk_wrap_psa(mbedtls_pk_context *pk, mbedtls_svc_key_id_t key) { assert(key == 1); pk->set = 1; return 0; }
'''

MAIN = r'''
int main(int argc, char **argv)
{
    assert(argc == 3);
    mode = argv[1];
    state = (uint32_t)strtoul(argv[2], NULL, 10);
    dtls_srtp_t dtls = {0};
    int ret = dtls_srtp_selfsign_cert(&dtls, false);
    printf("%d\n%s\n%s\n", ret, written.subject, written.issuer);
    for (size_t i = 0; i < written.serial_len; i++) printf("%02x", written.serial[i]);
    printf("\n");
    return 0;
}
'''


class EspPeerDtlsCertificateTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = tempfile.TemporaryDirectory()
        common = (SRC / 'dtls_common.h').read_text()
        identity = function(common, 'static int dtls_srtp_set_cert_identity(')
        cls.binaries = {}
        for name in ('dtls_srtp.c', 'dtls_srtp_v6.c'):
            v6 = int(name.endswith('_v6.c'))
            selfsign = function((SRC / name).read_text(), 'static int dtls_srtp_selfsign_cert(')
            source = Path(cls.tmp.name) / f'{name}.harness.c'
            source.write_text(HARNESS.replace('V6', str(v6)) + identity + '\n' + selfsign + MAIN)
            binary = Path(cls.tmp.name) / name.replace('.c', '')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            str(source), '-o', str(binary)], check=True)
            cls.binaries[name] = binary

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def certificate(self, name: str, mode: str, seed: int = 0) -> tuple[int, str, str, bytes]:
        lines = subprocess.run([str(self.binaries[name]), mode, str(seed)], check=True,
                               capture_output=True, text=True).stdout.split('\n')
        return int(lines[0]), lines[1], lines[2], bytes.fromhex(lines[3])

    def test_name_and_serial_come_from_the_random_generator(self) -> None:
        for name in self.binaries:
            with self.subTest(source=name):
                first = self.certificate(name, 'seed', 1)
                again = self.certificate(name, 'seed', 1)
                other = self.certificate(name, 'seed', 2)
                self.assertEqual(first[0], 0)
                self.assertEqual(first, again)
                self.assertNotEqual(first[1], other[1])
                self.assertNotEqual(first[3], other[3])

    def test_the_certificate_is_self_signed(self) -> None:
        for name in self.binaries:
            for seed in range(8):
                with self.subTest(source=name, seed=seed):
                    _, subject, issuer, _ = self.certificate(name, 'seed', seed)
                    self.assertRegex(subject, r'^CN=[0-9a-f]{16}$')
                    self.assertEqual(subject, issuer)

    def test_the_serial_is_a_positive_minimal_der_integer(self) -> None:
        for name in self.binaries:
            for mode in ('zero', 'ones', 'seed'):
                with self.subTest(source=name, mode=mode):
                    ret, _, _, serial = self.certificate(name, mode, 7)
                    self.assertEqual(ret, 0)
                    self.assertGreaterEqual(len(serial), 9)
                    self.assertLessEqual(len(serial), 20)
                    self.assertNotEqual(serial[0], 0)
                    self.assertLess(serial[0], 0x80)

    def test_no_certificate_without_random_bytes(self) -> None:
        for name in self.binaries:
            with self.subTest(source=name):
                ret, subject, _, serial = self.certificate(name, 'fail')
                self.assertNotEqual(ret, 0)
                self.assertEqual((subject, serial), ('', b''))


if __name__ == '__main__':
    unittest.main()
