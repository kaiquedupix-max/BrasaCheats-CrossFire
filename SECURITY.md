# Security and secret handling

- This repository is private but is not a vault. Never commit PFX/P12 files, signing passwords, API tokens, Discord credentials, `.env` files, or user account dumps.
- Signed driver binaries and public certificates are runtime artifacts; verify their SHA-256 and Authenticode status locally before using them.
- Kernel driver changes must be reviewed and tested in a disposable VM. Keep build ID 4079 consistent across the shared header, driver, and loader.
- Do not reload or replace a driver while CrossFire is running. Do not enable the optional trace path by guessing addresses.
- Report accidental secret exposure immediately; deleting a file in a later commit does not remove it from Git history. Rotate the exposed credential/key.