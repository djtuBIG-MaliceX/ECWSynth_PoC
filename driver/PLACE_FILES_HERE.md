# Place files in this directory

Defaults will assume the following files are present:

- CTAUD9X.VXD (sha1: `f4d78b72688df22ccff4e58971ef37e35b1c6df7`)
- DEFAULT.ECW (any ECW bank, usually the 2mb one by default)

At the time of writing, other driver versions or WDM variants are currently not supported as they still need to be mapped out
and reverse-engineered for equivalence.

Any ECW bank should work as long they are compatible with the original S/W Synth driver. 

The working VXD can be obtained from: https://vogonsdrivers.com/getfile.php?fileid=2168&menustate=0
Unzip and mount the ISO. The file you want is located in:

- SBLive_Drivers_Win9x_v31.zip\
    - SBLIVE.ISO
        - AUDIO\DRIVERS\VXD\98SE_ME\
            - CTAUD9X.VXD (384,162 bytes, 2003-09-24)
            - DEFAULT.ECW (2,259,067 bytes, 1999-09-23)

Default is also known as **EAPCI2M.ECW** Waveset.

The 4MB and 8MB Wavesets can be obtained at Creative's [support page](https://support.creative.com/downloads/searchdownloads.aspx?nLanguageLocale=1033&filename=ct4700&nPage=2).

