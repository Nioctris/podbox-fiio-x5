/***************************************************************************
 * Strict decimal parser for the bounded PLL172 retained-record command.
 ****************************************************************************/
#ifndef PLL172_RECORD_PARSE_H
#define PLL172_RECORD_PARSE_H

#include <stdbool.h>
#include <limits.h>

static inline bool fiiox5_pll172_parse_record_args(const char *text,
                                                    unsigned int *offset,
                                                    unsigned int *count)
{
    unsigned int values[2] = { 0, 0 };

    for (unsigned int field = 0; field < 2; ++field)
    {
        if (*text < '0' || *text > '9')
            return false;
        do
        {
            unsigned int digit = (unsigned int)(*text - '0');
            if (values[field] > (UINT_MAX - digit) / 10u)
                return false;
            values[field] = values[field] * 10u + digit;
            text++;
        }
        while (*text >= '0' && *text <= '9');

        if (field == 0)
        {
            if (*text != ' ')
                return false;
            do
                text++;
            while (*text == ' ');
        }
    }

    if (*text != '\0')
        return false;
    *offset = values[0];
    *count = values[1];
    return true;
}

/* Strict hexadecimal token parser for one-shot ARM/GO capabilities. It accepts
 * 1..8 ASCII hex digits only: no prefix, whitespace or trailing bytes. */
static inline bool fiiox5_pll172_parse_hex_token(const char *text,
                                                  unsigned long *token)
{
    unsigned long value = 0;
    unsigned int digits = 0;

    while (*text != '\0')
    {
        unsigned int digit;

        if (*text >= '0' && *text <= '9')
            digit = (unsigned int)(*text - '0');
        else if (*text >= 'a' && *text <= 'f')
            digit = (unsigned int)(*text - 'a') + 10u;
        else if (*text >= 'A' && *text <= 'F')
            digit = (unsigned int)(*text - 'A') + 10u;
        else
            return false;
        if (digits == 8 || value > (ULONG_MAX - digit) / 16u)
            return false;
        value = value * 16u + digit;
        digits++;
        text++;
    }

    if (digits == 0)
        return false;
    *token = value;
    return true;
}

#endif
