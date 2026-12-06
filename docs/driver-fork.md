# CrossFire Driver Architecture: Signed Service

## Runtime contract

The CrossFire loader uses the separately installed, signed `nvvhci` kernel
service. The service exposes `\\.\Kdrv4Mc` and must answer `GET_VERSION`
with the build ID from `shared/kdrv_shared.h` (`4079` in this checkout). The
loader package contains no mapper and no driver image; its build creates only
the overlay and embeds UI/configuration assets.

HVCI and VBS are not disabled or changed by the loader. If the installed service
cannot start or the device identity cannot be verified, startup stops instead
of trying an unsigned image, a temporary driver service, or a mapper.

## Loader startup gate

1. The loader refuses to start or restart the service while `crossfire.exe` is
   present.
2. An existing device is accepted only when its build matches and the
   `nvvhci` service is running.
3. If the device is absent, the loader may start only the installed `nvvhci`
   service, after checking again that CrossFire is closed, then verifies the
   device build before continuing.
4. An open but unverified or mismatched device is treated as ambiguous. The
   loader does not stack another driver over it.
5. The loader waits for CrossFire, launches the overlay, and monitors the game,
   overlay, and elevated Discord processes.

The direct overlay executable is a device client; it does not install, map, or
reload a driver. The loader closes its device handles when it exits. After a
game exit, the loader rechecks that no `crossfire.exe` remains before requesting
that the service stop. It never reloads or remaps the driver during a game
session.

## Driver interface

`Kdrv4Mc` provides the version handshake, supported process/module queries,
MouClass input, diagnostics, and an optional visibility-trace IOCTL. The trace
uses the packet in `shared/kdrv4mc_shared.h`; both configured RVAs default to
zero in the checked feature files, so that path is dormant by default. Its
runtime behavior has not been verified for the current game build.

`drivers/kdrv4-mouclass/driver4mc.c` is source for the separately signed driver
package. `loadercf/build_loadercf.bat` does not build, embed, sign, or install
that driver. Legacy mapper utilities elsewhere in the workspace are not part of
the CrossFire loader path.

## Verification boundary

Source checks and a loader/overlay package build do not prove that the service
starts on a particular machine or that the overlay renders visibly in a live
match. Check the loader's `[DRIVER]` identity log and the overlay's runtime log
for those separate results. The current five-versus-four player-count
transition still needs a live match verification.
