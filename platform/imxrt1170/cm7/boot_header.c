/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The FlexSPI NOR boot header the i.MX RT1176 boot ROM reads from flash, for
 * the M7 image (execute in place from 0x30000000).
 *
 *   0x30000400  FlexSPI configuration block (FCB): how to read the flash
 *   0x30001000  image vector table (IVT): where the image starts
 *   0x30001020  boot data: the image's address and size
 *   0x30002000  the vector table (startup_mimxrt1176.c)
 *
 * The FCB is for the MIMXRT1170-EVK's flash, an ISSI IS25WP128 (16 MB quad
 * SPI NOR): quad I/O fast read (0xEB) at 133 MHz, the read sample clock
 * looped back from the DQS pad, and 9 dummy cycles set in the flash's read
 * register (command 0xC0) before the ROM reads at full speed.  The layout is
 * the ROM's (i.MX RT1170 reference manual, FlexSPI NOR boot); the values are
 * NXP's for this board (the EVK's flash configuration in the MCUXpresso SDK),
 * rewritten here without the SDK's types.  Another flash part needs its own
 * block.
 */

#include <stdint.h>

/*-----------------------------------------------------------
* FlexSPI configuration block.
*----------------------------------------------------------*/

#define fcbTAG                      0x42464346UL   /* "FCFB" */
#define fcbVERSION                  0x56010400UL   /* V1.4.0 */

#define fcbREAD_SAMPLE_DQS_LOOPBACK 1U
#define fcbDEVICE_SERIAL_NOR        1U
#define fcbPADS_4                   4U
#define fcbSERIAL_CLOCK_133MHZ      7U
#define fcbCONFIG_CMD_GENERIC       1U

/* LUT instructions: two per 32-bit word, each opcode (6 bits), pad count
 * (2 bits) and operand (8 bits). */
#define lutCMD_SDR                  0x01U
#define lutRADDR_SDR                0x02U
#define lutWRITE_SDR                0x08U
#define lutREAD_SDR                 0x09U
#define lutDUMMY_SDR                0x0CU
#define lutSTOP                     0x00U
#define lutPAD_1                    0U
#define lutPAD_4                    2U

#define lutSEQ( cmd0, pad0, op0, cmd1, pad1, op1 )                                        \
    ( ( ( uint32_t ) ( op0 ) ) | ( ( uint32_t ) ( pad0 ) << 8 ) | ( ( uint32_t ) ( cmd0 ) << 10 ) | \
      ( ( uint32_t ) ( op1 ) << 16 ) | ( ( uint32_t ) ( pad1 ) << 24 ) | ( ( uint32_t ) ( cmd1 ) << 26 ) )

#define flashDUMMY_CYCLES           9U
#define flashSIZE_BYTES             ( 16UL * 1024UL * 1024UL )

/* LUT sequence numbers the ROM uses (four words each). */
#define lutSEQ_READ                 0U
#define lutSEQ_READ_STATUS          1U
#define lutSEQ_WRITE_ENABLE         3U
#define lutSEQ_SET_READ_REGISTER    12U

typedef struct
{
    uint8_t ucSequenceCount;
    uint8_t ucSequenceIndex;
    uint16_t usReserved;
} LutSequence_t;

typedef struct
{
    uint32_t ulTag;                     /* 0x000 */
    uint32_t ulVersion;                 /* 0x004 */
    uint32_t ulReserved0;               /* 0x008 */
    uint8_t ucReadSampleClockSource;    /* 0x00c */
    uint8_t ucCsHoldTime;               /* 0x00d */
    uint8_t ucCsSetupTime;              /* 0x00e */
    uint8_t ucColumnAddressWidth;       /* 0x00f */
    uint8_t ucDeviceModeConfigEnable;   /* 0x010 */
    uint8_t ucDeviceModeType;           /* 0x011 */
    uint16_t usWaitTimeConfigCommands;  /* 0x012 */
    LutSequence_t xDeviceModeSequence;  /* 0x014 */
    uint32_t ulDeviceModeArgument;      /* 0x018 */
    uint8_t ucConfigCommandEnable;      /* 0x01c */
    uint8_t ucConfigModeType[ 3 ];      /* 0x01d */
    LutSequence_t xConfigCommandSequences[ 3 ]; /* 0x020 */
    uint32_t ulReserved1;               /* 0x02c */
    uint32_t ulConfigCommandArguments[ 3 ]; /* 0x030 */
    uint32_t ulReserved2;               /* 0x03c */
    uint32_t ulControllerMiscOption;    /* 0x040 */
    uint8_t ucDeviceType;               /* 0x044 */
    uint8_t ucFlashPadType;             /* 0x045 */
    uint8_t ucSerialClockFrequency;     /* 0x046 */
    uint8_t ucLutCustomSequenceEnable;  /* 0x047 */
    uint32_t ulReserved3[ 2 ];          /* 0x048 */
    uint32_t ulFlashA1Size;             /* 0x050 */
    uint32_t ulFlashA2Size;             /* 0x054 */
    uint32_t ulFlashB1Size;             /* 0x058 */
    uint32_t ulFlashB2Size;             /* 0x05c */
    uint32_t ulCsPadOverride;           /* 0x060 */
    uint32_t ulSclkPadOverride;         /* 0x064 */
    uint32_t ulDataPadOverride;         /* 0x068 */
    uint32_t ulDqsPadOverride;          /* 0x06c */
    uint32_t ulTimeoutMs;               /* 0x070 */
    uint32_t ulCommandInterval;         /* 0x074 */
    uint16_t usDataValidTime[ 2 ];      /* 0x078 */
    uint16_t usBusyOffset;              /* 0x07c */
    uint16_t usBusyBitPolarity;         /* 0x07e */
    uint32_t ulLookupTable[ 64 ];       /* 0x080 */
    LutSequence_t xLutCustomSequences[ 12 ]; /* 0x180 */
    uint32_t ulReserved4[ 4 ];          /* 0x1b0 */
} FlexSPIMemoryConfig_t;

typedef struct
{
    FlexSPIMemoryConfig_t xMemory;      /* 0x000 */
    uint32_t ulPageSize;                /* 0x1c0 */
    uint32_t ulSectorSize;              /* 0x1c4 */
    uint8_t ucIpCommandSerialClock;     /* 0x1c8 */
    uint8_t ucIsUniformBlockSize;       /* 0x1c9 */
    uint8_t ucIsDataOrderSwapped;       /* 0x1ca */
    uint8_t ucReserved0;                /* 0x1cb */
    uint8_t ucSerialNorType;            /* 0x1cc */
    uint8_t ucNeedExitNoCommandMode;    /* 0x1cd */
    uint8_t ucHalfClockForNonRead;      /* 0x1ce */
    uint8_t ucNeedRestoreNoCommandMode; /* 0x1cf */
    uint32_t ulBlockSize;               /* 0x1d0 */
    uint32_t ulFlashStateContext;       /* 0x1d4 */
    uint32_t ulReserved2[ 10 ];         /* 0x1d8 */
} FlexSPINorConfig_t;

_Static_assert( sizeof( FlexSPIMemoryConfig_t ) == 0x1c0, "FCB memory configuration is 448 bytes" );
_Static_assert( sizeof( FlexSPINorConfig_t ) == 0x200, "FCB is 512 bytes" );

__attribute__( ( section( ".boot_hdr.conf" ), used ) )
const FlexSPINorConfig_t g_flexspi_nor_config =
{
    .xMemory =
    {
        .ulTag                     = fcbTAG,
        .ulVersion                 = fcbVERSION,
        .ucReadSampleClockSource   = fcbREAD_SAMPLE_DQS_LOOPBACK,
        .ucCsHoldTime              = 3U,
        .ucCsSetupTime             = 3U,
        .ulControllerMiscOption    = 0x10U,     /* safe configuration frequency */
        .ucDeviceType              = fcbDEVICE_SERIAL_NOR,
        .ucFlashPadType            = fcbPADS_4,
        .ucSerialClockFrequency    = fcbSERIAL_CLOCK_133MHZ,
        .ulFlashA1Size             = flashSIZE_BYTES,

        /* Set the flash's dummy cycles (read register bits 6:3) to match
         * the read sequence below. */
        .ucConfigCommandEnable     = 1U,
        .ucConfigModeType          = { fcbCONFIG_CMD_GENERIC },
        .xConfigCommandSequences   = { { .ucSequenceCount = 1U, .ucSequenceIndex = lutSEQ_SET_READ_REGISTER } },
        .ulConfigCommandArguments  = { flashDUMMY_CYCLES << 3 },

        .ulLookupTable =
        {
            [ 4 * lutSEQ_READ + 0 ]              = lutSEQ( lutCMD_SDR, lutPAD_1, 0xEBU, lutRADDR_SDR, lutPAD_4, 0x18U ),
            [ 4 * lutSEQ_READ + 1 ]              = lutSEQ( lutDUMMY_SDR, lutPAD_4, flashDUMMY_CYCLES, lutREAD_SDR, lutPAD_4, 0x04U ),
            [ 4 * lutSEQ_READ_STATUS + 0 ]       = lutSEQ( lutCMD_SDR, lutPAD_1, 0x05U, lutREAD_SDR, lutPAD_1, 0x04U ),
            [ 4 * lutSEQ_WRITE_ENABLE + 0 ]      = lutSEQ( lutCMD_SDR, lutPAD_1, 0x06U, lutSTOP, lutPAD_1, 0x00U ),
            [ 4 * lutSEQ_SET_READ_REGISTER + 0 ] = lutSEQ( lutCMD_SDR, lutPAD_1, 0xC0U, lutWRITE_SDR, lutPAD_1, 0x01U ),
        },
    },
    .ulPageSize             = 256U,
    .ulSectorSize           = 4096U,
    .ucIpCommandSerialClock = 1U,
    .ulBlockSize            = 65536U,
};

/*-----------------------------------------------------------
* Image vector table and boot data.
*----------------------------------------------------------*/

#define ivtHEADER    0x412000D1UL   /* tag 0xD1, length 0x2000, version 4.1 */

typedef struct
{
    uint32_t ulHeader;
    uint32_t ulEntry;               /* the vector table */
    uint32_t ulReserved1;
    uint32_t ulDcd;                 /* no device configuration data */
    uint32_t ulBootData;
    uint32_t ulSelf;
    uint32_t ulCsf;                 /* no secure boot */
    uint32_t ulReserved2;
} ImageVectorTable_t;

typedef struct
{
    uint32_t ulStart;               /* image start: the flash base */
    uint32_t ulSize;                /* bytes the ROM must treat as the image */
    uint32_t ulPlugin;              /* 0: not a plug-in */
    uint32_t ulReserved;
} BootData_t;

/* From the linker script. */
extern void ( * const g_vectors[] )( void );   /* startup_mimxrt1176.c */
extern const uint32_t __flash_start[];
extern const uint32_t __flash_image_size[];   /* a symbol whose value is the size */

__attribute__( ( section( ".boot_hdr.boot_data" ), used ) )
const BootData_t g_boot_data =
{
    .ulStart    = ( uint32_t ) __flash_start,
    .ulSize     = ( uint32_t ) __flash_image_size,
    .ulPlugin   = 0U,
    .ulReserved = 0xFFFFFFFFUL,
};

__attribute__( ( section( ".boot_hdr.ivt" ), used ) )
const ImageVectorTable_t g_image_vector_table =
{
    .ulHeader    = ivtHEADER,
    .ulEntry     = ( uint32_t ) g_vectors,
    .ulReserved1 = 0U,
    .ulDcd       = 0U,
    .ulBootData  = ( uint32_t ) &g_boot_data,
    .ulSelf      = ( uint32_t ) &g_image_vector_table,
    .ulCsf       = 0U,
    .ulReserved2 = 0U,
};
