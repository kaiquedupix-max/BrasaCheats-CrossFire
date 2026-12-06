# CrossFire driver and signing inventory

## Included runtime artifacts

The project includes source and signed driver images requested for reproducible private development. Each copy is separate; compare SHA-256 rather than assuming identical filenames mean identical payloads.

| Path | Bytes | SHA-256 | Windows signature check | Meaning |
|---|---:|---|---|---|
| `tools/loader/nvvhci.sys` | 28,408 | `70931510BED92E13BAB03F62857B679131BCF522E28D166C32E2D7514C73A5EF` | Valid on source machine | Current embedded driver image; expected protocol build 4079. |
| `Assinatura Drivers/nvvhci.sys` | 23,376 | `C7E4BD904036C0D829DF0757C9D4563B3A5B387F8E64D982184E32E63B045C7C` | Valid on source machine | Older signed image; not the loader's current embedded image. |
| `Assinatura Drivers/kdrv4mc.sys` | 15,872 | `1F87A1D736B72E7B79CE28FAA80B131FADCDAB9BC73A041E77523F038CD54469` | Not signed | Build output/source-history artifact; do not treat as the current signed release. |
| `Assinatura Drivers/kdrv4mc_unsigned.sys` | 15,872 | same as above | Not signed | Explicit unsigned copy. |

Signature status is local-machine evidence at packaging time, not a promise of trust on every Windows installation. Verify after checkout:

```powershell
Get-AuthenticodeSignature .\tools\loader\nvvhci.sys | Format-List Status,StatusMessage,SignerCertificate
Get-FileHash .\tools\loader\nvvhci.sys -Algorithm SHA256
```

The public `.cer` files in `loadercf/assets/`, `tools/loader/`, and `Assinatura Drivers/` are public certificate-chain material used by the current trust path. A certificate is not a private key, but importing it changes certificate stores; review `loadercf/trust.cpp` and the loader flow before running the package.

## Source and protocol identity

- `drivers/kdrv4-mouclass/driver4mc.c`: current MouClass fork source; `drivers/kdrv4-mouclass/build.bat` produces an unsigned build output.
- `driver/driver.c`: related base driver source; not the driver selected by the current CrossFire package script.
- `shared/kdrv_shared.h`: shared packet definitions and `KDRV_BUILD_ID 4079u`.
- `shared/kdrv4mc_shared.h`: appended MouClass IOCTLs and packet structures.
- `loadercf/loadercf.rc`: resource IDs and driver resource selected by the loader build.
- The user-mode client must continue to reject mismatched driver builds. Never change only one side of the version contract.

## Deliberately excluded

`current_cert.pfx`, `Guangzhou_Kingteller.pfx`, `KEY.txt`, `signtool.exe`, `sign.bat`, and `Assinatura Drivers/AGENTS.md` are not included. PFX files are exportable private signing keys and the adjacent text file may hold a password; a private GitHub repository is not an acceptable secret store. The project can compile and use the already-signed runtime artifact without those private keys. If a new release must be signed, use a separately managed key vault/offline signing environment and rotate any key/password that has already been exposed.

## Driver safety and lifecycle

The driver runs in kernel mode and has a larger failure/security impact than the overlay. Use a VM/test machine and the matching Windows/WDK when developing. The loader documentation forbids replacing or reloading the driver while the game process is active and does not use kdmapper. Do not package an unsigned image as though it were signed, and do not claim a signature was verified based on a filename or old log.