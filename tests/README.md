# Installed patch management tests (Nintendo Switch)

## Automated host regression

From the repository root on Linux (C++17 compiler):

```sh
g++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -g tests/patch_management_test.cpp -o /tmp/yamanx-patch-test
/tmp/yamanx-patch-test
```

This uses a temporary filesystem, never a real SD card. Covers complete, partial, missing and malformed manifests; validation of title IDs and file paths; idempotent missing-file cleanup; protection of unrelated and shared ExeFS files; persistent hide/unhide markers; list visibility and storage labels.

## Build

Build using the existing devkitPro Makefile (`make -j4`) with the project's Switch portlibs. Do not commit generated ELF/NRO/NACP/build files.

## Manual Nintendo Switch acceptance checklist

- Open **Yüklü Oyunlar**; select a game marked **Yüklü Değil**; choose **Listeden Gizle (Y)** or tap the button. It disappears only in this tab, while remaining in the catalog and favorites.
- Restart YamaNX; verify the item remains hidden. Press R3 (right stick click), or tap **Gizlenenleri göster**, select the hidden card and choose **Listeye Ekle (Y)**. Hide all unpatched items and verify the banner still permits restoring them.
- Install a previously hidden title's patch from the catalog; it must appear in Installed even if previously hidden.
- A complete manifest with base application on SD shows **Yüklü**. With the game in system memory or on a cartridge it shows **Oyun NAND'da** or **Oyun Kartuşta**; a missing application shows **Oyun Yok**. Unknown NS status must not be presented as missing.
- Remove one listed patch file on a disposable test installation: **Yama Eksik**. Remove all listed files while leaving the manifest: **Yama SD'de Yok**. Both remain removable.
- Select a tracked patch and press A/tap **KALDIR**; verify B/tap **Vazgeç** leaves all files untouched. Confirm and verify that the manifest and its remaining files are gone; unrelated files and game/save data remain untouched. Shared ExeFS paths listed in another manifest remain.
- Verify a tracked title absent from the downloaded/cached catalog can still be removed from Installed (fallback name is its title ID).
- Try the same actions with controller and touchscreen, while online and offline; check navigation, sorting, search, favorites, and app restart.
- A corrupt/unsafe manifest must show **Yama Belirsiz** and must not remove arbitrary files. A failed removal must preserve the manifest for recovery/retry.

Hardware validation requires a Switch and disposable test SD data; host tests cannot exercise Nintendo NS services, FAT driver behavior or SDL touch rendering.
