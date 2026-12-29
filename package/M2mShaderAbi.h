/* SPDX-License-Identifier: MIT */
#ifndef M2M_SHADER_ABI_H
#define M2M_SHADER_ABI_H
/* Constants of the M2M compute shaders (dword offsets in the shader's constant file) and the layout of the coefficient table. */
enum {
    M2mSrcBase = 0,       /* 64-bit GPU address of the source plane */
    M2mSrcStride = 2,
    M2mFlags = 3,
    M2mDstBase = 4,       /* 64-bit GPU address of the destination plane */
    M2mDstStride = 6,
    M2mDstWordOff = 7,    /* byte offset in a row of the first word touched, 4-byte aligned */
    M2mDstW = 8,          /* destination rectangle in elements */
    M2mDstH = 9,
    M2mDstY = 10,
    M2mFirstSkip = 11,    /* elements of the first word left of the rectangle */
    M2mStepX = 12,        /* source elements per output element, 12.20 */
    M2mStepY = 13,
    M2mOffX = 14,         /* source position of output element 0 in whole phases (1/32); the 15 bits below them are in M2mFillWord, X then Y */
    M2mOffY = 15,
    M2mClampX0 = 16,      /* first and last source element that may be read */
    M2mClampX1 = 17,
    M2mClampY0 = 18,
    M2mClampY1 = 19,
    M2mFirstTapX = 20,    /* offset of the first tap from the centre element (signed) */
    M2mTapsX = 21,        /* 1..16 */
    M2mFirstTapY = 22,
    M2mTapsY = 23,
    M2mCoefBase = 24,     /* 64-bit GPU address of the coefficient tables */
    M2mGridW = 26,        /* words per row */
    M2mLowBits = 27,      /* unused low bits of a sample (6 for 10 bit in 16) */
    M2mFillWord = 28,
    /* The copy shaders read M2mOffX and M2mOffY as the whole source element of output element 0 (after a reversal). */
    M2mParamDwords = 32
};
enum {
    M2mFlagFill = 1, M2mFlagReverseX = 2, M2mFlagReverseY = 4,   /* source axes read from their far end */
    M2mFlagSwap = 8,                                             /* output rows follow the source's X axis */
    M2mFlagHalfX = 16, M2mFlagHalfY = 32,  /* chroma filtered on the luma grid: 64 table rows, centre parity in bit 5 */
    M2mFlagPackedSrc = 64,                 /* the source has three 10 bit samples in a word, the first in the low bits */
    M2mFlagWideSrc = 128                   /* the source has 10 bit samples in the high bits of 16 and the destination 8 bit samples */
};
/* m2m_shaders: one filter shader per element class (the last two write three 10 bit samples in a word), then one copy shader per element size (1, 2 and 4 bytes). */
enum {M2mFilterShaders = 7, M2mCopyShaders = 3, M2mShaderCount = M2mFilterShaders + M2mCopyShaders};
enum {
    M2mLocalX = 8, M2mLocalY = 8,
    M2mTableRows = 64, M2mTableTaps = 16,   /* int16 coefficients, 4.12 */
    M2mVTable = M2mTableRows * M2mTableTaps * 2,
    M2mTableBytes = 2 * M2mVTable
};
#endif
