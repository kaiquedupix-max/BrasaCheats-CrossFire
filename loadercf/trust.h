#pragma once
#include <windows.h>

// Install the embedded trust chain (TSA root, signer, intermediate) into the
// local machine certificate stores.  Idempotent: skips certs already present.
// Returns true when every cert is in its target store.
bool trust_install(void);

// Verify the on-disk driver file at |sys_path| using WinVerifyTrust and pin
// the signer thumbprint.  Populates |out_msg| (up to |msg_len|) with a
// human-readable status on failure.
// Returns true only when the signature chain validates and the signer matches.
bool trust_verify(const wchar_t *sys_path, char *out_msg, size_t msg_len);

// Remove exactly the thumbprints installed by trust_install().
// Called from the bypass-analysis cleanup flow.
void trust_remove(void);
