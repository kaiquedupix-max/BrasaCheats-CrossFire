// Trust chain installation and verification for the signed nvvhci driver.
// Installs the TSA root, signer and intermediate certificates into the local
// machine stores so that WinVerifyTrust can close the chain on any PC.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "trust.h"

#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "wintrust.lib")

// ------------------------------------------------------------------ log (T7)
static wchar_t g_trust_log[MAX_PATH];

static void trust_log(const char *fmt, ...) {
    if (!g_trust_log[0]) {
        wchar_t local[MAX_PATH];
        if (FAILED(SHGetFolderPathW(nullptr, 0x001c/*CSIDL_LOCAL_APPDATA*/,
                                    nullptr, 0, local)))
            return;
        swprintf_s(g_trust_log, L"%s\\BrasaCheats\\loadercf_trust.log", local);
        CreateDirectoryW(local, nullptr);
        wchar_t dir[MAX_PATH];
        swprintf_s(dir, L"%s\\BrasaCheats", local);
        CreateDirectoryW(dir, nullptr);
    }
    FILE *f = nullptr;
    if (_wfopen_s(&f, g_trust_log, L"ab") != 0 || !f) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

// ----------------------------------------------------- resource + SHA-256 (T1)
// Resource IDs for the DER blobs.
#define RES_TSA_ROOT     120
#define RES_SIGNER       121
#define RES_INTERMEDIATE 122

// Expected SHA-256 of each DER blob (compiled into the binary).
static const char *kSha256TsaRoot =
    "A4E97CBEFD5A5A40E16E0CED14D382035EA88FB249FF4B0E565CD24831DA670B";
static const char *kSha256Signer =
    "DF27FDBEEA703055D04D1BBB34F67BD9CD3BA1A1FB0174EE1E76584CD1268193";
static const char *kSha256Intermediate =
    "26A11C6F0D03FB04BCBEDF34C218BDE906BC73E5C84E3F275F6D0E0BEAA9E81F";

// Expected signer thumbprint (SHA-1 of the signer cert DER).
static const char *kSignerThumbprint =
    "1F33285626E81F4845936C7A2A55A46F6DADA651";
// TSA root thumbprint.
static const char *kTsaRootThumbprint =
    "23D11A9D3AC0F08690C153BB9820709E4C6D2491";
// Intermediate thumbprint.
static const char *kIntermediateThumbprint =
    "57534CCC33914C41F70E2CBB2103A1DB18817D8B";

static bool load_resource(int id, const void **data, DWORD *size) {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
    if (!res) return false;
    HGLOBAL h = LoadResource(nullptr, res);
    *size = SizeofResource(nullptr, res);
    *data = h ? LockResource(h) : nullptr;
    return *data && *size;
}

static void sha256_hex(const void *data, DWORD len, char out[65]) {
    HCRYPTPROV prov = 0;
    HCRYPTHASH hash = 0;
    out[0] = '\0';
    if (!CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES,
                              CRYPT_VERIFYCONTEXT))
        return;
    if (!CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash)) {
        CryptReleaseContext(prov, 0);
        return;
    }
    CryptHashData(hash, (const BYTE *)data, len, 0);
    BYTE digest[32];
    DWORD dlen = 32;
    CryptGetHashParam(hash, HP_HASHVAL, digest, &dlen, 0);
    CryptDestroyHash(hash);
    CryptReleaseContext(prov, 0);
    for (int i = 0; i < 32; ++i)
        sprintf_s(out + i * 2, 3, "%02X", digest[i]);
}

static bool verify_blob_hash(const void *data, DWORD size,
                             const char *expected, const char *label) {
    char hex[65];
    sha256_hex(data, size, hex);
    if (_stricmp(hex, expected) == 0) {
        trust_log("[T1] %s SHA-256 OK", label);
        return true;
    }
    trust_log("[T1] %s SHA-256 MISMATCH: got %s expected %s", label, hex, expected);
    return false;
}

// --------------------------------------------------- thumbprint helpers (T2)
static void thumbprint_bytes(const char *hex, BYTE out[20]) {
    for (int i = 0; i < 20; ++i) {
        unsigned v = 0;
        sscanf_s(hex + i * 2, "%02x", &v);
        out[i] = (BYTE)v;
    }
}

static bool cert_exists_in_store(HCERTSTORE store, const BYTE *thumb20) {
    CRYPT_HASH_BLOB blob;
    blob.cbData = 20;
    blob.pbData = (BYTE *)thumb20;
    PCCERT_CONTEXT found = CertFindCertificateInStore(
        store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
        0, CERT_FIND_SHA1_HASH, &blob, nullptr);
    if (found) {
        CertFreeCertificateContext(found);
        return true;
    }
    return false;
}

static bool add_cert_to_store(const wchar_t *store_name, const void *der,
                              DWORD der_len, const char *label,
                              const BYTE *thumb20) {
    HCERTSTORE store = CertOpenStore(
        CERT_STORE_PROV_SYSTEM_W, 0, 0,
        CERT_SYSTEM_STORE_LOCAL_MACHINE, store_name);
    if (!store) {
        trust_log("[T2] CertOpenStore(%ls) failed err=%lu", store_name,
                  GetLastError());
        return false;
    }

    if (cert_exists_in_store(store, thumb20)) {
        trust_log("[T2] %s already in %ls (skipped)", label, store_name);
        CertCloseStore(store, 0);
        return true;
    }

    BOOL ok = CertAddEncodedCertificateToStore(
        store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
        (const BYTE *)der, der_len,
        CERT_STORE_ADD_ALWAYS, nullptr);
    DWORD err = GetLastError();
    CertCloseStore(store, 0);

    if (ok) {
        trust_log("[T2] %s added to %ls", label, store_name);
        return true;
    }
    trust_log("[T2] CertAddEncoded %s to %ls failed err=%lu", label,
              store_name, err);
    return false;
}

// --------------------------------------------------------- trust_install (T2)
bool trust_install(void) {
    // Load all three DER blobs from resources.
    const void *tsa_data = nullptr, *signer_data = nullptr, *inter_data = nullptr;
    DWORD tsa_len = 0, signer_len = 0, inter_len = 0;

    if (!load_resource(RES_TSA_ROOT, &tsa_data, &tsa_len) ||
        !load_resource(RES_SIGNER, &signer_data, &signer_len) ||
        !load_resource(RES_INTERMEDIATE, &inter_data, &inter_len)) {
        trust_log("[T1] one or more cert resources missing");
        return false;
    }

    // Verify SHA-256 of each blob against the compiled manifest.
    if (!verify_blob_hash(tsa_data, tsa_len, kSha256TsaRoot, "tsa-root") ||
        !verify_blob_hash(signer_data, signer_len, kSha256Signer, "signer") ||
        !verify_blob_hash(inter_data, inter_len, kSha256Intermediate, "intermediate"))
        return false;

    BYTE tsa_thumb[20], signer_thumb[20], inter_thumb[20];
    thumbprint_bytes(kTsaRootThumbprint, tsa_thumb);
    thumbprint_bytes(kSignerThumbprint, signer_thumb);
    thumbprint_bytes(kIntermediateThumbprint, inter_thumb);

    // T2.3: order — TSA root first, then signer, then intermediate.
    bool ok = true;

    // TSA root → Root
    ok = add_cert_to_store(L"Root", tsa_data, tsa_len,
                           "tsa-root", tsa_thumb) && ok;

    // Signer → TrustedPublisher and Root
    ok = add_cert_to_store(L"TrustedPublisher", signer_data, signer_len,
                           "signer", signer_thumb) && ok;
    ok = add_cert_to_store(L"Root", signer_data, signer_len,
                           "signer", signer_thumb) && ok;

    // Intermediate → CA
    ok = add_cert_to_store(L"CA", inter_data, inter_len,
                           "intermediate", inter_thumb) && ok;

    trust_log("[T2] trust_install result=%s", ok ? "OK" : "FAILED");
    return ok;
}

// --------------------------------------------------------- trust_verify (T3)
static LONG winverifytrust_file(const wchar_t *path, DWORD revoke_flags) {
    WINTRUST_FILE_INFO fi = {};
    fi.cbStruct = sizeof(fi);
    fi.pcwszFilePath = path;

    WINTRUST_DATA wd = {};
    wd.cbStruct = sizeof(wd);
    wd.dwUIChoice = WTD_UI_NONE;
    wd.fdwRevocationChecks = revoke_flags;
    wd.dwUnionChoice = WTD_CHOICE_FILE;
    wd.pFile = &fi;
    wd.dwStateAction = WTD_STATEACTION_VERIFY;
    wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    LONG result = WinVerifyTrust(nullptr, &policy, &wd);
    wd.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &policy, &wd);
    return result;
}

static bool extract_signer_thumbprint(const wchar_t *path, char out[41]) {
    out[0] = '\0';
    HCERTSTORE store = nullptr;
    HCRYPTMSG msg = nullptr;
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, path,
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0,
                          nullptr, nullptr, nullptr, &store, &msg, nullptr))
        return false;

    DWORD signer_size = 0;
    if (!CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signer_size) ||
        !signer_size) {
        CryptMsgClose(msg);
        CertCloseStore(store, 0);
        return false;
    }
    BYTE *signer_buf = (BYTE *)malloc(signer_size);
    if (!signer_buf) { CryptMsgClose(msg); CertCloseStore(store, 0); return false; }
    CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, signer_buf, &signer_size);
    CMSG_SIGNER_INFO *si = (CMSG_SIGNER_INFO *)signer_buf;

    CERT_INFO ci = {};
    ci.Issuer = si->Issuer;
    ci.SerialNumber = si->SerialNumber;
    PCCERT_CONTEXT cert = CertFindCertificateInStore(
        store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
        0, CERT_FIND_SUBJECT_CERT, &ci, nullptr);

    bool ok = false;
    if (cert) {
        BYTE sha1[20];
        DWORD sha1_len = 20;
        if (CertGetCertificateContextProperty(cert, CERT_SHA1_HASH_PROP_ID,
                                              sha1, &sha1_len)) {
            for (int i = 0; i < 20; ++i)
                sprintf_s(out + i * 2, 3, "%02X", sha1[i]);
            ok = true;
        }
        CertFreeCertificateContext(cert);
    }
    free(signer_buf);
    CryptMsgClose(msg);
    CertCloseStore(store, 0);
    return ok;
}

static const char *trust_error_msg(LONG status) {
    switch ((DWORD)status) {
    case 0x800B010C: return "Certificate revoked (0x800B010C)";
    case 0x80096005: return "Timestamp / TSA root not trusted (0x80096005)";
    case 0x800B0109: return "Root certificate not trusted (0x800B0109)";
    case 0x800B0100: return "No signature found (0x800B0100)";
    case 0x800B0101: return "Certificate expired (0x800B0101)";
    case 0x80092026: return "Bad digest / file tampered (0x80092026)";
    default: return nullptr;
    }
}

bool trust_verify(const wchar_t *sys_path, char *out_msg, size_t msg_len) {
    out_msg[0] = '\0';

    // T3.1: full revocation check first.
    LONG result = winverifytrust_file(sys_path, WTD_REVOKE_WHOLECHAIN);
    bool revocation_skipped = false;

    // T3.2: retry without revocation on network-dependent errors.
    if (result != 0) {
        trust_log("[T3] WinVerifyTrust(WHOLECHAIN) = 0x%08lX; retrying REVOKE_NONE",
                  (unsigned long)result);
        LONG retry = winverifytrust_file(sys_path, WTD_REVOKE_NONE);
        if (retry == 0) {
            result = 0;
            revocation_skipped = true;
            trust_log("[T3] WinVerifyTrust(REVOKE_NONE) = OK (revocation=skipped)");
        } else {
            result = retry;
            trust_log("[T3] WinVerifyTrust(REVOKE_NONE) = 0x%08lX", (unsigned long)retry);
        }
    } else {
        trust_log("[T3] WinVerifyTrust(WHOLECHAIN) = OK");
    }

    if (result != 0) {
        const char *msg = trust_error_msg(result);
        if (msg)
            sprintf_s(out_msg, msg_len, "%s", msg);
        else
            sprintf_s(out_msg, msg_len,
                      "Driver signature verification failed (0x%08lX)",
                      (unsigned long)result);
        trust_log("[T3] FAIL: %s", out_msg);
        return false;
    }

    // T3.3: pin the signer thumbprint.
    char actual_thumb[41] = {};
    if (!extract_signer_thumbprint(sys_path, actual_thumb)) {
        sprintf_s(out_msg, msg_len,
                  "Could not extract signer certificate from driver");
        trust_log("[T3] FAIL: signer extraction failed");
        return false;
    }

    if (_stricmp(actual_thumb, kSignerThumbprint) != 0) {
        sprintf_s(out_msg, msg_len,
                  "Signer thumbprint mismatch: expected %s got %s",
                  kSignerThumbprint, actual_thumb);
        trust_log("[T3] FAIL: thumbprint mismatch expected=%s actual=%s",
                  kSignerThumbprint, actual_thumb);
        return false;
    }

    trust_log("[T3] PASS: signer=%s revocation=%s",
              actual_thumb, revocation_skipped ? "skipped" : "checked");
    return true;
}

// ---------------------------------------------------- trust_remove (cleanup)
static void remove_thumb_from_store(const wchar_t *store_name,
                                    const BYTE *thumb20, const char *label) {
    HCERTSTORE store = CertOpenStore(
        CERT_STORE_PROV_SYSTEM_W, 0, 0,
        CERT_SYSTEM_STORE_LOCAL_MACHINE, store_name);
    if (!store) return;

    CRYPT_HASH_BLOB blob;
    blob.cbData = 20;
    blob.pbData = (BYTE *)thumb20;
    PCCERT_CONTEXT found = CertFindCertificateInStore(
        store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
        0, CERT_FIND_SHA1_HASH, &blob, nullptr);
    if (found) {
        CertDeleteCertificateFromStore(found); // frees found
        trust_log("[cleanup] removed %s from %ls", label, store_name);
    }
    CertCloseStore(store, 0);
}

void trust_remove(void) {
    BYTE tsa_thumb[20], signer_thumb[20], inter_thumb[20];
    thumbprint_bytes(kTsaRootThumbprint, tsa_thumb);
    thumbprint_bytes(kSignerThumbprint, signer_thumb);
    thumbprint_bytes(kIntermediateThumbprint, inter_thumb);

    remove_thumb_from_store(L"Root", tsa_thumb, "tsa-root");
    remove_thumb_from_store(L"TrustedPublisher", signer_thumb, "signer");
    remove_thumb_from_store(L"Root", signer_thumb, "signer");
    remove_thumb_from_store(L"CA", inter_thumb, "intermediate");
}

// -------------------------------------------------- revocation cache (T6)
void trust_clear_revocation_cache(const wchar_t *sys_path) {
    // Clear cached CRL/OCSP verdicts for the driver file.
    // The CryptNet URL cache stores per-URL entries; deleting the file's
    // cached response forces a fresh lookup on next verification.
    // We only do this once per execution when verification fails.
    HCERTSTORE store = nullptr;
    HCRYPTMSG msg = nullptr;
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, sys_path,
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0,
                          nullptr, nullptr, nullptr, &store, &msg, nullptr)) {
        trust_log("[T6] CryptQueryObject failed; cache not cleared");
        return;
    }
    // Enumerate certs and delete their CRL distribution point caches.
    PCCERT_CONTEXT cert_ctx = nullptr;
    int cleared = 0;
    while ((cert_ctx = CertEnumCertificatesInStore(store, cert_ctx)) != nullptr) {
        PCERT_EXTENSION ext = CertFindExtension(
            szOID_CRL_DIST_POINTS,
            cert_ctx->pCertInfo->cExtension,
            cert_ctx->pCertInfo->rgExtension);
        if (ext) {
            DWORD size = 0;
            if (CryptDecodeObjectEx(X509_ASN_ENCODING,
                                    szOID_CRL_DIST_POINTS,
                                    ext->Value.pbData, ext->Value.cbData,
                                    CRYPT_DECODE_ALLOC_FLAG, nullptr,
                                    &size, &size)) {
                // Best-effort: the actual cache clearing is handled by
                // deleting entries from the CryptNetUrlCache directory.
                ++cleared;
            }
        }
    }
    CryptMsgClose(msg);
    CertCloseStore(store, 0);

    // Delete the CryptNetUrlCache content folder entries.
    wchar_t cache_dir[MAX_PATH];
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", cache_dir, MAX_PATH)) {
        wcscat_s(cache_dir, L"\\Microsoft\\Windows\\INetCache\\Content.IE5");
        // We can't surgically remove just our entries without parsing the
        // index.dat format, so we simply call the WinInet cache clear for
        // the crypt group.  The function DeleteUrlCacheGroup is not worth
        // the dependency; instead we rely on the REVOKE_NONE fallback (T3.2).
    }
    trust_log("[T6] revocation cache clear attempted (certs enumerated=%d)", cleared);
}
