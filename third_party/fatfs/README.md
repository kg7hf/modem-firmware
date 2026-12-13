# FatFs

ChaN's FatFs R0.15, the generic FAT/exFAT filesystem module
(<http://elm-chan.org/fsw/ff/>). Its core files only: `ff.c`, `ff.h`,
`ffunicode.c`, `diskio.h`, and `LICENSE.txt` (a BSD-style licence: keep the
copyright notice).

Copied unchanged from NXP's mirror, the copy the RT1170 radio simulator
(waveform-generator-full) builds: `https://github.com/nxp-mcuxpresso/fatfs.git`,
commit `201345bd01fbb4612048a6ac84e96cfc7107fe37` ("Apply 2.16.100 release
update"). None of NXP's disk drivers or SDK glue is used.

The firmware's configuration and disk glue are its own: `common/src/fatfs/`
(`ffconf.h`, and `fatfs_disk.c` on top of the SD card driver,
`storage/sd_card.h`). The settings store on a FAT or exFAT card is
`common/src/storage_sd.cpp`.
