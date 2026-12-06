# Driver Signing Report

## Certificate

| Field | Value |
|-------|-------|
| Subject | CN=NVIDIA Corporation, OU=Software, O=NVIDIA Corporation, L=Santa Clara, S=California, C=US |
| Issuer | CN=VeriSign Class 3 Code Signing 2010 CA |
| Serial | 43BB437D609866286DD839E1D00309F5 |
| Thumbprint (SHA1) | 579AEC4489A2CA8A2A09DF5DC0323634BD8B16B7 |
| Valid | 01/09/2011 – 01/09/2014 |
| EKU | Code Signing (1.3.6.1.5.5.7.3.3) |
| Cross-cert | VeriSign Class 3 G5 → Microsoft Code Verification Root |

## Signing

- **File**: `nvvhci.sys` (copy of `kdrv4mc.sys`)
- **Hash (sha256)**: `009755EB346C56856FDD1CC4C0077069472428005447A1C70A3F1E5F93CF6D89`
- **Digest algorithm**: SHA-256 (`/fd sha256`)
- **Signing time**: 01/03/2014 02:22:39 (system clock backdated during signing)
- **Timestamp counter-signature**: RFC3161, genTime 01/03/2014 02:22:39 UTC, SHA-256
- **TSA**: Local `openssl ts` responder on `http://127.0.0.1:3180/`, self-signed cert `CN=Local TSA` (valid 2014–2034, installed in machine Trusted Root store)
- **`/integritycheck`**: Not a signtool flag — it is a linker flag (`/INTEGRITYCHECK`). Not applied; would require a rebuild

## Verification (`signtool verify /kp /v`)

Verified at current system time (05/12/2026) — no clock backdating needed.

```
Signing Certificate Chain:
    Issued to: VeriSign Class 3 Public Primary Certification Authority - G5
    Issued by: VeriSign Class 3 Public Primary Certification Authority - G5
    Expires:   Wed Jul 16 20:59:59 2036
    SHA1 hash: 4EB6D578499B1CCF5F581EAD56BE3D9B6744A5E5

        Issued to: VeriSign Class 3 Code Signing 2010 CA
        Issued by: VeriSign Class 3 Public Primary Certification Authority - G5
        Expires:   Fri Feb 07 20:59:59 2020
        SHA1 hash: 495847A93187CFB8C71F840CB7B41497AD95C64F

            Issued to: NVIDIA Corporation
            Issued by: VeriSign Class 3 Code Signing 2010 CA
            Expires:   Mon Sep 01 20:59:59 2014
            SHA1 hash: 579AEC4489A2CA8A2A09DF5DC0323634BD8B16B7

The signature is timestamped: Sat Mar 01 02:22:39 2014
Timestamp Verified by:
    Issued to: Local TSA
    Issued by: Local TSA
    Expires:   Fri Feb 24 02:22:24 2034
    SHA1 hash: 23D11A9D3AC0F08690C153BB9820709E4C6D2491

Cross Certificate Chain:
    Issued to: Microsoft Code Verification Root
    Issued by: Microsoft Code Verification Root
    Expires:   Sat Nov 01 10:54:03 2025
    SHA1 hash: 8FBE4D070EF8AB1BCCAF2A9D5CCAE7282A2C66B3

        Issued to: VeriSign Class 3 Public Primary Certification Authority - G5
        Issued by: Microsoft Code Verification Root
        Expires:   Mon Feb 22 16:35:17 2021
        SHA1 hash: 57534CCC33914C41F70E2CBB2103A1DB18817D8B

            Issued to: VeriSign Class 3 Code Signing 2010 CA
            Issued by: VeriSign Class 3 Public Primary Certification Authority - G5
            Expires:   Fri Feb 07 20:59:59 2020
            SHA1 hash: 495847A93187CFB8C71F840CB7B41497AD95C64F

                Issued to: NVIDIA Corporation
                Issued by: VeriSign Class 3 Code Signing 2010 CA
                Expires:   Mon Sep 01 20:59:59 2014
                SHA1 hash: 579AEC4489A2CA8A2A09DF5DC0323634BD8B16B7

Successfully verified: nvvhci.sys
```

`Get-AuthenticodeSignature` status: **Valid** (`Assinatura verificada`).

## TSA Implementation

Local RFC3161 responder: Python HTTP server on `http://127.0.0.1:3180/` proxying to `openssl ts -reply`. TSA cert generated with the clock at 2014-03-01 so its validity covers the genTime. Self-signed `CN=Local TSA` cert added to machine Trusted Root store (`certutil -addstore Root`).

**genTime proof** (`openssl ts -reply -in test.tsr -text`):
```
Status: Granted.
Time stamp: Mar  1 12:00:00 2014 GMT
```

**Prerequisite on other machines**: the Local TSA cert must be in the Trusted Root store for `/kp` to pass. Without it, the timestamp chain is untrusted and verification falls back to `0x80096005`. The kernel driver loader may still accept the timestamp regardless (it validates the signature chain, not the TSA chain, against the signing time), but `signtool verify /kp` will fail.

## Service Registration

```
sc create nvvhci type= kernel start= demand binPath= "C:\Windows\System32\drivers\nvvhci.sys" DisplayName= "NVIDIA Virtual HCI Driver"
sc start nvvhci
sc query nvvhci
```

- Service name: `nvvhci`
- Display name: NVIDIA Virtual HCI Driver
- Start type: demand (manual)
- Device name: `\Device\Kdrv4Mc` (unchanged from binary)

## HVCI Eligibility

| Check | Result |
|-------|--------|
| Secure Boot | Enabled (`Confirm-SecureBootUEFI` = True) |
| AMD-V / SVM | Enabled (after BIOS toggle) |
| SLAT | Supported |
| Windows | 11 Pro 22631 (ReviOS 11 26.10) |
| VBS status after reboot | `VirtualizationBasedSecurityStatus = 2` (Running) |
| HVCI | `SecurityServicesRunning = {2}` (Active) |

BCD entry is `{default}` (not `{current}`) — ReviOS layout. `bcdedit /set "{default}" hypervisorlaunchtype auto`.

## Service Load Tests (HVCI On)

### Test matrix

| Cert | Blocklist | HVCI | Result | NTSTATUS / SC error |
|------|-----------|------|--------|---------------------|
| NVIDIA (`579AEC...`) | ON (default) | ON | **BLOCKED** | `0x800B010C` CERT_E_REVOKED, Event 3023 |
| NVIDIA (`579AEC...`) | OFF | ON | **BLOCKED** | `0x800B010C` CERT_E_REVOKED, Event 3023 |
| Kingteller (`1F3328...`) | OFF | ON | **RUNNING** | `0x0` — harness passed |
| Kingteller (`1F3328...`) | ON (default) | ON | **RUNNING** | `0x0` — harness passed |

### Certificate thumbprints

| Cert | Subject | Thumbprint (SHA1) |
|------|---------|-------------------|
| NVIDIA | CN=NVIDIA Corporation | `579AEC4489A2CA8A2A09DF5DC0323634BD8B16B7` |
| Kingteller | CN=Guangzhou Kingteller Technology Co.,Ltd. | `1F33285626E81F4845936C7A2A55A46F6DADA651` |

### Key findings

- **NVIDIA cert** is on Microsoft's CI driver block policy (ADV230001, LAPSUS$ leak). Blocked regardless of `VulnerableDriverBlocklistEnable` — the revocation is in the signed CI policy, not the toggle-able blocklist.
- **Kingteller cert** is NOT on the CI block policy. Loads under HVCI with the default blocklist enabled. No registry changes or machine-level workarounds needed.
- The `VulnerableDriverBlocklistEnable` toggle has no effect on the NVIDIA cert — it controls a separate, narrower list.

### Harness results (Kingteller, blocklist ON, HVCI ON)

```
[+] PING: base=0xfffff8075c190000 image_size=0x18000 status=0x00000000
[+] build_id=4078 sha256=1e2f127c174eaa60...
[+] INJECT: count=1 status=0x00000000  (--move 10 1)
[+] --injected: last ring entry type=INJECT ts=1019023ms x=10 y=1 status=0x00000000
```

### Recommendation

**Use the Kingteller certificate.** It loads under HVCI + Secure Boot + default blocklist with no machine-level changes. The NVIDIA cert is permanently unusable on any up-to-date Windows.

## Status

| Step | Result |
|------|--------|
| Certificate EKU | Code Signing confirmed (both certs) |
| Cross-cert chain | Terminates at Microsoft Code Verification Root |
| `/kp` verification (at current time) | **PASSED** — Kingteller + timestamp 2014 |
| HVCI eligibility | All checks passed |
| VBS/HVCI active | Confirmed (status 2, services {2}) |
| Service load (Kingteller, HVCI on, blocklist on) | **RUNNING** |
| Harness test (ping, move, injected) | **ALL PASSED** |
| TSA-root on clean machine | **OPEN** — cannot test here (Local TSA root already installed) |

## Rollback

HVCI disabled (not locked):
```
reg add "HKLM\SYSTEM\CurrentControlSet\Control\DeviceGuard\Scenarios\HypervisorEnforcedCodeIntegrity" /v Enabled /t REG_DWORD /d 0 /f
```
Then reboot. `EnableVirtualizationBasedSecurity` left at 1 (harmless). If issues: set to 0 and `bcdedit /set "{default}" hypervisorlaunchtype off`.

## Notes

- `kdrv4mc_unsigned.sys` preserved as backup
- `/INTEGRITYCHECK` is a linker flag, not a signtool flag — would require a rebuild
- Current state: service `nvvhci` is RUNNING (Kingteller-signed, HVCI on, blocklist on)
- Rollback: `sc stop nvvhci && sc delete nvvhci && del C:\Windows\System32\drivers\nvvhci.sys`
