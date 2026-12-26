# Place files in this directory

You mainly only need the ECW files: at least one sound bank (for example `DEFAULT.ECW`, the 2 MB bank) is required.

As of now, the Creative driver binaries are optional and only required if you want to use the mapped native VxD/WDM engines or the original drivers under Unicorn; the default `decompiled` engine needs no driver image.

Put the files here:

- **ECW sound bank (required; at least one):** for example `DEFAULT.ECW` (the 2 MB bank). Any compatible ECW bank should work with the original S/W Synth driver.
- **Driver binaries (optional; x86 only):**
  - `CTAUD9X.VXD` (sha1: `f4d78b72688df22ccff4e58971ef37e35b1c6df7`) — Win9x VxD (`--driver vxd`/Unicorn; explicit `--driver vxd --vxd PATH`/config `vxd=` activates the mapped native loader; default `--driver decompiled` does not need it)
  - `CTAUD2K.SYS` (sha1: `e46306d3aed38525e86915a825937fc1f25ec3f2`) — WDM driver (`--driver wdm`)

The source driver `CTAUD2K.SYS` placed here comes from `DRIVERS/WDM/WIN2K_XP/CTAUD2K.SYS` in the Creative AudioPCI driver package (366,160 bytes, 2003-11-19).

ARM and macOS builds use the compiled CTAUD9X engine directly and cannot load these original x86 Creative driver files.

The working VXD can be obtained from: https://vogonsdrivers.com/getfile.php?fileid=2168&menustate=0
Unzip and mount the ISO. The file you want is located in:

- SBLive_Drivers_Win9x_v31.zip\
    - SBLIVE.ISO
        - AUDIO\DRIVERS\
            - VXD\98SE_ME\
                - CTAUD9X.VXD (384,162 bytes, 2003-09-24)
                - DEFAULT.ECW (2,259,067 bytes, 1999-09-23)
            - WDM\
                - COMMON\
                    - DEFAULT.ECW (2,259,067 bytes, 1999-09-23)
                - WIN2K_XP\
                    - CTAUD2K.SYS (366,160 bytes, 2003-11-19)

Default is also known as **EAPCI2M.ECW** Waveset.

The 4MB and 8MB Wavesets can be obtained at Creative's [support page](https://support.creative.com/downloads/searchdownloads.aspx?nLanguageLocale=1033&filename=ct4700&nPage=2).
