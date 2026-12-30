/*
 * SemanticLoweredBlock.cpp
 *
 * The label names of lowered code (see SemanticLoweredBlock.h).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/sarray.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

cString SemanticLabel::getBlockLabel(uint64 guestAddress)
{
    char text[40];
    snprintf(text, sizeof(text), "B_%llx", (unsigned long long)guestAddress);
    return cString(text);
}

cString SemanticLabel::getExitLabel()
{
    // The neutral name: each target which keeps an older name publishes its own
    return cString("dismount_exit");
}

// Return true if 'name' is 'prefix' and '_', then at least one character, all
// of them decimal digits (and the lowercase hexadecimal letters when
// 'hexadecimal' is set)
static bool isPrefixedLabel(const cString& name, char prefix, bool hexadecimal)
{
    const uint length = name.length();
    if (length < 3)
        return false;
    cSArray<char> text = name.getASCIIstring();
    const char* buffer = text.getBuffer();
    if ((buffer[0] != prefix) || (buffer[1] != '_'))
        return false;
    for (uint i = 2; i < length; i++)
    {
        const char c = buffer[i];
        const bool isDigit = (c >= '0') && (c <= '9');
        const bool isHexLetter = hexadecimal && (c >= 'a') && (c <= 'f');
        if (!isDigit && !isHexLetter)
            return false;
    }
    return true;
}

bool SemanticLabel::isLocalLabelName(const cString& name)
{
    return isPrefixedLabel(name, 'L', false);
}

bool SemanticLabel::isBlockLabelName(const cString& name)
{
    return isPrefixedLabel(name, 'B', true);
}
