// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT License.

// Microbenchmark for the UTF-16/UTF-32 path in lttngh_EventProbe.
//
// It models the work done per logged event for:
//   baseline      - scan to get UTF-8 size, then transcode once per recorder.
//   encode-once   - scan once, encode each field once into an arena, then have
//                   each recorder copy its slot. Per-event scratch allocation.
//   encode-reuse  - same as encode-once, but the scratch arena is retained
//                   (the production change uses a thread-local buffer).
//
// Build:
//   gcc -O2 -I../../src BenchUtf.c -o BenchUtf
// Run:
//   ./BenchUtf

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 199309L
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "LttngUtf.h"

#ifdef _WIN32
#include <windows.h>
#endif

// Must match lttngh_TRANSCODE_SCRATCH_TLS_MAX in LttngHelpers.c: the production
// probe does not retain buffers larger than this between events.
#define ScratchReuseMax (64u * 1024u)

enum
{
    TypeStringUtf16 = 0,
    TypeStringUtf32,
    TypeSequenceUtf16,
    TypeSequenceUtf32,
};

struct Field
{
    void const* Data;
    uint32_t Size;
    uint8_t Type;
    uint16_t Length;
};

typedef struct
{
    double Baseline;
    double EncodeOnce;
    double EncodeReuse;
} Result;

static double NowSeconds(void)
{
#ifdef _WIN32
    LARGE_INTEGER frequency;
    LARGE_INTEGER counter;

    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart / (double)frequency.QuadPart;
#else
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

static unsigned CountCodeUnits(struct Field const* pField)
{
    unsigned cch;

    switch (pField->Type)
    {
    case TypeStringUtf16:
        cch = pField->Size / (unsigned)sizeof(char16_t);
        cch -= 1; // Size includes NUL.
        if (cch > 65535)
        {
            cch = (cch == ~0u) ? 0 : 65535;
        }
        break;

    case TypeStringUtf32:
        cch = pField->Size / (unsigned)sizeof(char32_t);
        cch -= 1; // Size includes NUL.
        if (cch > 65535)
        {
            cch = (cch == ~0u) ? 0 : 65535;
        }
        break;

    case TypeSequenceUtf16:
        cch = pField->Size / (unsigned)sizeof(char16_t);
        if (cch > 65535)
        {
            cch = 65535;
        }
        break;

    default:
        cch = pField->Size / (unsigned)sizeof(char32_t);
        if (cch > 65535)
        {
            cch = 65535;
        }
        break;
    }

    return cch;
}

static unsigned ComputeSizes(
    struct Field* pFields,
    unsigned cFields,
    unsigned* pcbData,
    unsigned* pcbMaxSlot,
    unsigned* pcbArena)
{
    unsigned cbData = 0;
    unsigned cbMaxSlot = 0;
    unsigned cbArena = 0;
    unsigned i;

    for (i = 0; i != cFields; i += 1)
    {
        struct Field* const pField = &pFields[i];
        unsigned cbUtf8;
        unsigned cbSlot;

        if (pField->Type == TypeStringUtf16 || pField->Type == TypeSequenceUtf16)
        {
            cbUtf8 = Utf16ToUtf8Size((char16_t const*)pField->Data, CountCodeUnits(pField));
        }
        else
        {
            cbUtf8 = Utf32ToUtf8Size((char32_t const*)pField->Data, CountCodeUnits(pField));
        }

        if (cbUtf8 > 65535)
        {
            cbUtf8 = 65535;
        }

        pField->Length = (uint16_t)cbUtf8;

        if (pField->Type == TypeStringUtf16 || pField->Type == TypeStringUtf32)
        {
            cbSlot = cbUtf8 + 1; // NUL.
        }
        else
        {
            cbSlot = cbUtf8 + 2; // 16-bit length prefix.
        }

        cbData += cbSlot;
        cbArena += cbSlot;
        if (cbSlot > cbMaxSlot)
        {
            cbMaxSlot = cbSlot;
        }
    }

    *pcbData = cbData;
    *pcbMaxSlot = cbMaxSlot;
    *pcbArena = cbArena;
    return cbData;
}

static unsigned EncodeString(
    struct Field const* pField,
    unsigned char* pbUtf8)
{
    unsigned cbUtf8Written;

    if (pField->Type == TypeStringUtf16)
    {
        cbUtf8Written = Utf16ToUtf8(
            (char16_t const*)pField->Data,
            (unsigned)(pField->Size / sizeof(char16_t)),
            pbUtf8, pField->Length);
    }
    else
    {
        cbUtf8Written = Utf32ToUtf8(
            (char32_t const*)pField->Data,
            (unsigned)(pField->Size / sizeof(char32_t)),
            pbUtf8, pField->Length);
    }

    pbUtf8[cbUtf8Written] = 0;
    {
        size_t const iNul = strlen((char*)pbUtf8);
        if (iNul != pField->Length)
        {
            memset(pbUtf8 + iNul, '#', pField->Length - iNul);
            pbUtf8[pField->Length] = 0;
        }
    }

    return (unsigned)pField->Length + 1u;
}

static unsigned EncodeSequence(
    struct Field const* pField,
    unsigned char* pbUtf8)
{
    unsigned cbUtf8Written;

    if (pField->Type == TypeSequenceUtf16)
    {
        cbUtf8Written = Utf16ToUtf8(
            (char16_t const*)pField->Data,
            (unsigned)(pField->Size / sizeof(char16_t)),
            pbUtf8 + sizeof(uint16_t), pField->Length);
    }
    else
    {
        cbUtf8Written = Utf32ToUtf8(
            (char32_t const*)pField->Data,
            (unsigned)(pField->Size / sizeof(char32_t)),
            pbUtf8 + sizeof(uint16_t), pField->Length);
    }

    if (cbUtf8Written != pField->Length)
    {
        memset(pbUtf8 + sizeof(uint16_t) + cbUtf8Written,
            '#', pField->Length - cbUtf8Written);
        cbUtf8Written = pField->Length;
    }

    {
        uint16_t const cbLength = (uint16_t)cbUtf8Written;
        memcpy(pbUtf8, &cbLength, sizeof(uint16_t));
    }

    return cbUtf8Written + (unsigned)sizeof(uint16_t);
}

static unsigned EncodeField(
    struct Field const* pField,
    unsigned char* pbUtf8)
{
    if (pField->Type == TypeStringUtf16 || pField->Type == TypeStringUtf32)
    {
        return EncodeString(pField, pbUtf8);
    }

    return EncodeSequence(pField, pbUtf8);
}

// Original behavior: one small stack buffer, heap if the largest single field
// needs more, and a fresh transcode for every recorder.
static void RunBaseline(
    struct Field* pFields,
    unsigned cFields,
    unsigned cListeners,
    unsigned char* pbSink)
{
    unsigned cbData;
    unsigned cbMaxSlot;
    unsigned cbArena;
    unsigned char stackScratch[256];
    unsigned char* pbScratch = stackScratch;
    unsigned l;

    ComputeSizes(pFields, cFields, &cbData, &cbMaxSlot, &cbArena);

    if (cbMaxSlot > sizeof(stackScratch))
    {
        pbScratch = (unsigned char*)malloc(cbMaxSlot);
        if (pbScratch == NULL)
        {
            abort();
        }
    }

    for (l = 0; l != cListeners; l += 1)
    {
        unsigned off = 0;
        unsigned i;

        for (i = 0; i != cFields; i += 1)
        {
            unsigned const cb = EncodeField(&pFields[i], pbScratch);
            memcpy(pbSink + (size_t)l * cbData + off, pbScratch, cb);
            off += cb;
        }
    }

    if (pbScratch != stackScratch)
    {
        free(pbScratch);
    }
}

// New behavior: one arena holding every encoded field, encoded once, then
// copied by every recorder. `pbReuse` may be NULL to model per-event malloc.
static void RunEncodeOnce(
    struct Field* pFields,
    unsigned cFields,
    unsigned cListeners,
    unsigned char* pbSink,
    unsigned char** ppbReuse,
    unsigned* pcbReuse)
{
    unsigned cbData;
    unsigned cbMaxSlot;
    unsigned cbArena;
    unsigned char stackScratch[256];
    unsigned char* pbScratch = stackScratch;
    unsigned char* pbPerEvent = NULL;
    int const reuse = ppbReuse != NULL;
    unsigned l;

    ComputeSizes(pFields, cFields, &cbData, &cbMaxSlot, &cbArena);

    if (cbArena > sizeof(stackScratch))
    {
        // Retention is capped exactly like the production probe: larger arenas
        // are allocated and freed for every event.
        if (reuse && cbArena <= ScratchReuseMax)
        {
            if (*pcbReuse < cbArena)
            {
                free(*ppbReuse);
                *ppbReuse = (unsigned char*)malloc(cbArena);
                if (*ppbReuse == NULL)
                {
                    abort();
                }

                *pcbReuse = cbArena;
            }

            pbScratch = *ppbReuse;
        }
        else
        {
            pbPerEvent = (unsigned char*)malloc(cbArena);
            if (pbPerEvent == NULL)
            {
                abort();
            }

            pbScratch = pbPerEvent;
        }
    }

    {
        unsigned off = 0;
        unsigned i;

        for (i = 0; i != cFields; i += 1)
        {
            off += EncodeField(&pFields[i], pbScratch + off);
        }
    }

    for (l = 0; l != cListeners; l += 1)
    {
        unsigned off = 0;
        unsigned i;

        for (i = 0; i != cFields; i += 1)
        {
            unsigned cb;

            if (pFields[i].Type == TypeStringUtf16 || pFields[i].Type == TypeStringUtf32)
            {
                cb = (unsigned)pFields[i].Length + 1u;
            }
            else
            {
                cb = (unsigned)pFields[i].Length + (unsigned)sizeof(uint16_t);
            }

            memcpy(pbSink + (size_t)l * cbData + off, pbScratch + off, cb);
            off += cb;
        }
    }

    free(pbPerEvent);
}

static uint64_t Checksum(unsigned char const* pb, size_t cb)
{
    uint64_t hash = 1469598103934665603ull;
    size_t i;

    for (i = 0; i != cb; i += 1)
    {
        hash ^= pb[i];
        hash *= 1099511628211ull;
    }

    return hash;
}

static double TimeVariant(
    int variant,
    struct Field* pFields,
    unsigned cFields,
    unsigned cListeners,
    unsigned char* pbSink,
    unsigned char** ppbReuse,
    unsigned* pcbReuse,
    unsigned cIterations)
{
    double best = 1e300;
    unsigned rep;

    for (rep = 0; rep != 3; rep += 1)
    {
        double const start = NowSeconds();
        unsigned i;

        for (i = 0; i != cIterations; i += 1)
        {
            if (variant == 0)
            {
                RunBaseline(pFields, cFields, cListeners, pbSink);
            }
            else if (variant == 1)
            {
                RunEncodeOnce(pFields, cFields, cListeners, pbSink, NULL, NULL);
            }
            else
            {
                RunEncodeOnce(pFields, cFields, cListeners, pbSink, ppbReuse, pcbReuse);
            }
        }

        {
            double const elapsed = NowSeconds() - start;
            if (elapsed < best)
            {
                best = elapsed;
            }
        }
    }

    return best;
}

static Result RunCase(
    char const* pszName,
    struct Field* pFields,
    unsigned cFields,
    unsigned cListeners)
{
    unsigned cbData;
    unsigned cbMaxSlot;
    unsigned cbArena;
    unsigned char* pbSink;
    unsigned char* pbSink2;
    unsigned char* pbReuse = NULL;
    unsigned cbReuse = 0;
    unsigned long long cbOutputPerEvent;
    unsigned long long cbTarget = 64ull * 1024ull * 1024ull;
    unsigned cIterations;
    Result result;
    unsigned i;

    ComputeSizes(pFields, cFields, &cbData, &cbMaxSlot, &cbArena);

    pbSink = (unsigned char*)calloc((size_t)cListeners * (cbData ? cbData : 1), 1);
    pbSink2 = (unsigned char*)calloc((size_t)cListeners * (cbData ? cbData : 1), 1);
    if (pbSink == NULL || pbSink2 == NULL)
    {
        abort();
    }

    // Correctness gate: all three models must produce identical event bytes.
    RunBaseline(pFields, cFields, cListeners, pbSink);
    RunEncodeOnce(pFields, cFields, cListeners, pbSink2, NULL, NULL);
    if (memcmp(pbSink, pbSink2, (size_t)cListeners * cbData) != 0)
    {
        fprintf(stderr, "FAIL: encode-once output differs from baseline (%s)\n", pszName);
        exit(1);
    }

    memset(pbSink2, 0, (size_t)cListeners * cbData);
    RunEncodeOnce(pFields, cFields, cListeners, pbSink2, &pbReuse, &cbReuse);
    if (memcmp(pbSink, pbSink2, (size_t)cListeners * cbData) != 0)
    {
        fprintf(stderr, "FAIL: encode-reuse output differs from baseline (%s)\n", pszName);
        exit(1);
    }

    cbOutputPerEvent = (unsigned long long)cbData * cListeners;
    cIterations = (unsigned)(cbTarget / (cbOutputPerEvent ? cbOutputPerEvent : 1));
    if (cIterations < 20)
    {
        cIterations = 20;
    }

    if (cIterations > 2000000)
    {
        cIterations = 2000000;
    }

    // Warm up all variants.
    for (i = 0; i != 3; i += 1)
    {
        RunBaseline(pFields, cFields, cListeners, pbSink);
        RunEncodeOnce(pFields, cFields, cListeners, pbSink, NULL, NULL);
        RunEncodeOnce(pFields, cFields, cListeners, pbSink, &pbReuse, &cbReuse);
    }

    result.Baseline = TimeVariant(0, pFields, cFields, cListeners, pbSink, &pbReuse, &cbReuse, cIterations);
    result.EncodeOnce = TimeVariant(1, pFields, cFields, cListeners, pbSink, &pbReuse, &cbReuse, cIterations);
    result.EncodeReuse = TimeVariant(2, pFields, cFields, cListeners, pbSink, &pbReuse, &cbReuse, cIterations);

    result.Baseline = result.Baseline * 1e9 / cIterations;
    result.EncodeOnce = result.EncodeOnce * 1e9 / cIterations;
    result.EncodeReuse = result.EncodeReuse * 1e9 / cIterations;

    printf("%-22s %3u %10.0f %12.0f %12.0f %9.2fx %8.1f\n",
        pszName,
        cListeners,
        result.Baseline,
        result.EncodeOnce,
        result.EncodeReuse,
        result.Baseline / result.EncodeReuse,
        (double)cbOutputPerEvent /
            (result.EncodeReuse * 1e-9) / 1e6);

    printf("  correctness: %016llx\n", (unsigned long long)Checksum(pbSink, (size_t)cListeners * cbData));

    free(pbReuse);
    free(pbSink);
    free(pbSink2);
    return result;
}

static char16_t* MakeUtf16String(unsigned cchContent)
{
    unsigned const cch = cchContent + 1;
    char16_t* pch = (char16_t*)malloc((size_t)cch * sizeof(char16_t));
    unsigned i = 0;

    if (pch == NULL)
    {
        abort();
    }

    while (i < cchContent)
    {
        unsigned const k = i % 64;

        if (k == 0)
        {
            pch[i++] = 0x20AC; // 3 bytes
        }
        else if (k == 1)
        {
            pch[i++] = 0x00E9; // 2 bytes
        }
        else if (k == 2 && i + 1 < cchContent)
        {
            pch[i++] = 0xD83D; // surrogate pair, 4 bytes
            pch[i++] = 0xDE00;
        }
        else
        {
            pch[i] = (char16_t)('a' + (i % 26));
            i += 1;
        }
    }

    pch[cchContent] = 0;
    return pch;
}

static char32_t* MakeUtf32String(unsigned cchContent)
{
    unsigned const cch = cchContent + 1;
    char32_t* pch = (char32_t*)malloc((size_t)cch * sizeof(char32_t));
    unsigned i = 0;

    if (pch == NULL)
    {
        abort();
    }

    while (i < cchContent)
    {
        unsigned const k = i % 64;

        if (k == 0)
        {
            pch[i++] = 0x20AC; // 3 bytes
        }
        else if (k == 1)
        {
            pch[i++] = 0x1F600; // 4 bytes
        }
        else if (k == 2)
        {
            pch[i++] = 0x4000000; // 6-byte path
        }
        else if (k == 3)
        {
            pch[i++] = 0x80000000; // 7-byte path
        }
        else
        {
            pch[i] = (char32_t)('a' + (i % 26));
            i += 1;
        }
    }

    pch[cchContent] = 0;
    return pch;
}

int main(void)
{
    static unsigned const lengths[] = { 16, 256, 4096, 16384, 65535 };
    unsigned i;

    printf("UTF-16 event string; times are ns per event, MB/s is encoded output\n");
    printf("%-22s %3s %10s %12s %12s %10s %8s\n",
        "case", "rcr", "baseline", "encode-once", "encode-reuse", "speedup", "MB/s");

    for (i = 0; i != sizeof(lengths) / sizeof(lengths[0]); i += 1)
    {
        char16_t* const pch = MakeUtf16String(lengths[i]);
        struct Field field = { pch, (uint32_t)((lengths[i] + 1) * sizeof(char16_t)), TypeStringUtf16, 0 };
        char name[32];
        unsigned listeners;

        snprintf(name, sizeof(name), "utf16-string-%u", lengths[i]);

        for (listeners = 1; listeners <= 8; listeners *= 2)
        {
            RunCase(name, &field, 1, listeners);
        }

        free(pch);
    }

    printf("\nUTF-32 event string\n");

    for (i = 0; i != sizeof(lengths) / sizeof(lengths[0]); i += 1)
    {
        char32_t* const pch = MakeUtf32String(lengths[i]);
        struct Field field = { pch, (uint32_t)((lengths[i] + 1) * sizeof(char32_t)), TypeStringUtf32, 0 };
        char name[32];

        snprintf(name, sizeof(name), "utf32-string-%u", lengths[i]);
        RunCase(name, &field, 1, 4);
        free(pch);
    }

    printf("\nThree UTF-16 fields in one event\n");

    {
        char16_t* const pch0 = MakeUtf16String(4096);
        char16_t* const pch1 = MakeUtf16String(4096);
        char16_t* const pch2 = MakeUtf16String(4096);
        struct Field fields[3] = {
            { pch0, (uint32_t)(4097 * sizeof(char16_t)), TypeStringUtf16, 0 },
            { pch1, (uint32_t)(4097 * sizeof(char16_t)), TypeStringUtf16, 0 },
            { pch2, (uint32_t)(4097 * sizeof(char16_t)), TypeStringUtf16, 0 },
        };

        RunCase("three-utf16-4096", fields, 3, 4);
        free(pch0);
        free(pch1);
        free(pch2);
    }

    printf("\nUTF-16 sequence (no NUL terminator)\n");

    for (i = 0; i != 3; i += 1)
    {
        static unsigned const seqLengths[] = { 256, 4096, 65535 };
        char16_t* const pch = MakeUtf16String(seqLengths[i]);
        struct Field field = { pch, (uint32_t)(seqLengths[i] * sizeof(char16_t)), TypeSequenceUtf16, 0 };
        char name[32];

        snprintf(name, sizeof(name), "utf16-seq-%u", seqLengths[i]);
        RunCase(name, &field, 1, 4);
        free(pch);
    }

    return 0;
}
