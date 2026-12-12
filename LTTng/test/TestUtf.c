// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT License.

// Correctness tests for the UTF conversion helpers shared by the event probe
// and the benchmark. These do not need an LTTng session.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "LttngUtf.h"

// Do not use assert: NDEBUG would turn these checks into no-ops in release
// builds, which is exactly when the tests are run by CTest.
static void Require(
    int condition,
    char const* pszCondition,
    int line)
{
    if (!condition)
    {
        fprintf(stderr, "FAIL: %s (line %d)\n", pszCondition, line);
        exit(1);
    }
}

#define REQUIRE(condition) Require(!!(condition), #condition, __LINE__)

static void Check16(
    char16_t const* pch16,
    unsigned cch16,
    unsigned char const* pbExpected,
    unsigned cbExpected)
{
    unsigned char buffer[64];
    unsigned const cbSize = Utf16ToUtf8Size(pch16, cch16);
    unsigned cbWritten;

    REQUIRE(cbSize == cbExpected);
    cbWritten = Utf16ToUtf8(pch16, cch16, buffer, sizeof(buffer));
    REQUIRE(cbWritten == cbExpected);
    REQUIRE(memcmp(buffer, pbExpected, cbExpected) == 0);

    if (cbExpected != 0)
    {
        // Truncation must not write past the supplied capacity.
        memset(buffer, 0xcc, sizeof(buffer));
        cbWritten = Utf16ToUtf8(pch16, cch16, buffer, cbExpected - 1);
        REQUIRE(cbWritten <= cbExpected - 1);
        REQUIRE(memcmp(buffer, pbExpected, cbWritten) == 0);
    }
}

static void Check32(
    char32_t const* pch32,
    unsigned cch32,
    unsigned cbExpected,
    unsigned char bFirst)
{
    unsigned char buffer[64];
    unsigned const cbSize = Utf32ToUtf8Size(pch32, cch32);
    unsigned cbWritten;

    REQUIRE(cbSize == cbExpected);
    cbWritten = Utf32ToUtf8(pch32, cch32, buffer, sizeof(buffer));
    REQUIRE(cbWritten == cbExpected);
    REQUIRE(buffer[0] == bFirst);

    if (cbExpected != 0)
    {
        memset(buffer, 0xcc, sizeof(buffer));
        cbWritten = Utf32ToUtf8(pch32, cch32, buffer, cbExpected - 1);
        REQUIRE(cbWritten <= cbExpected - 1);
    }
}

int main(void)
{
    {
        static char16_t const ascii[] = { 'a', 'b', 'c' };
        static unsigned char const expected[] = { 'a', 'b', 'c' };
        Check16(ascii, 3, expected, 3);
    }

    {
        static char16_t const twoByte[] = { 0x00e9 };
        static unsigned char const expected[] = { 0xc3, 0xa9 };
        Check16(twoByte, 1, expected, 2);
    }

    {
        static char16_t const threeByte[] = { 0x20ac };
        static unsigned char const expected[] = { 0xe2, 0x82, 0xac };
        Check16(threeByte, 1, expected, 3);
    }

    {
        static char16_t const pair[] = { 0xd83d, 0xde00 };
        static unsigned char const expected[] = { 0xf0, 0x9f, 0x98, 0x80 };
        Check16(pair, 2, expected, 4);
    }

    {
        // Unmatched surrogates are preserved, not rejected.
        static char16_t const high[] = { 0xd800 };
        static unsigned char const expected[] = { 0xed, 0xa0, 0x80 };
        Check16(high, 1, expected, 3);
    }

    {
        static char16_t const low[] = { 0xdc00 };
        static unsigned char const expected[] = { 0xed, 0xb0, 0x80 };
        Check16(low, 1, expected, 3);
    }

    {
        static char16_t const empty[] = { 0 };
        Check16(empty, 0, (unsigned char const*)"", 0);
    }

    {
        struct TestCase
        {
            char32_t Value;
            unsigned cb;
            unsigned char First;
        };
        static struct TestCase const cases[] = {
            { 0x00000041, 1, 0x41 },
            { 0x0000007f, 1, 0x7f },
            { 0x00000080, 2, 0xc2 },
            { 0x000007ff, 2, 0xdf },
            { 0x00000800, 3, 0xe0 },
            { 0x0000ffff, 3, 0xef },
            { 0x00010000, 4, 0xf0 },
            { 0x001fffff, 4, 0xf7 },
            { 0x00200000, 5, 0xf8 },
            { 0x03ffffff, 5, 0xfb },
            { 0x04000000, 6, 0xfc },
            { 0x7fffffff, 6, 0xfd },
            { 0x80000000, 7, 0xfe },
        };
        unsigned i;

        for (i = 0; i != sizeof(cases) / sizeof(cases[0]); i += 1)
        {
            Check32(&cases[i].Value, 1, cases[i].cb, cases[i].First);
        }
    }

    printf("UTF conversion tests passed\n");
    return 0;
}
