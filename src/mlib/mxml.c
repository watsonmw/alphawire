#include "mlib/mxml.h"

void MXml_Init(MXml* parser, MStrView xml) {
    parser->xml = xml;
    parser->cur = xml.str;
    parser->lineStart = xml.str;
    parser->line = 1;
    parser->error = MXmlError_NONE;
    parser->state = MXmlState_TEXT;
}

// XML delimiters are ASCII, so scanning bytes also works for UTF-8 text.
static char MXml_PeekAt(const MXml* p, size_t offset) {
    if (!p->xml.size || offset >= p->xml.size - (size_t)(p->cur - p->xml.str)) {
        return '\0';
    }
    return p->cur[offset];
}

static char MXml_Peek(const MXml* p) {
    return MXml_PeekAt(p, 0);
}

static void MXml_Advance(MXml* p) {
    if (*p->cur++ == '\n') {
        p->line++;
        p->lineStart = p->cur;
    }
}

static void MXml_SkipWS(MXml* p) {
    while (MCharIsAnyWhitespace(MXml_Peek(p))) {
        MXml_Advance(p);
    }
}

static void MXml_SkipWord(MXml* p, b32 stopAtEquals) {
    char c = MXml_Peek(p);
    while (c && !MCharIsAnyWhitespace(c) && c != '>' && c != '/' && !(stopAtEquals && c == '=')) {
        MXml_Advance(p);
        c = MXml_Peek(p);
    }
}

MXmlToken MXml_NextToken(MXml* p) {
    MXmlToken token = {0};

    if (p->state == MXmlState_IN_TAG) {
        MXml_SkipWS(p);
        if (MXml_Peek(p) == '>') {
            MXml_Advance(p);
            p->state = MXmlState_TEXT;
            token.type = MXmlTokenType_TAG_END;
            return token;
        }
        if (MXml_Peek(p) == '/') {
            if (MXml_PeekAt(p, 1) != '>') {
                p->error = MXml_PeekAt(p, 1) ? MXmlError_SYNTAX_ERROR : MXmlError_UNEXPECTED_EOF;
                token.type = MXmlTokenType_ERROR;
                return token;
            }
            MXml_Advance(p); MXml_Advance(p);
            p->state = MXmlState_TEXT;
            token.type = MXmlTokenType_TAG_SELF_CLOSE;
            return token;
        }
        if (MXml_Peek(p) == '\0') {
            token.type = MXmlTokenType_EOF;
            return token;
        }

        // Attribute name
        const char* start = p->cur;
        MXml_SkipWord(p, TRUE);
        token.type = MXmlTokenType_ATTR_NAME;
        token.name = MStrViewMakeP(start, (u32)(p->cur - start));

        MXml_SkipWS(p);
        if (MXml_Peek(p) == '=') {
            MXml_Advance(p);
            MXml_SkipWS(p);
            char quote = 0;
            if (MXml_Peek(p) == '"' || MXml_Peek(p) == '\'') {
                quote = MXml_Peek(p);
                MXml_Advance(p);
            }
            start = p->cur;
            if (quote) {
                while (MXml_Peek(p) && MXml_Peek(p) != quote) {
                    MXml_Advance(p);
                }
                token.value = MStrViewMakeP(start, (u32)(p->cur - start));
                if (MXml_Peek(p) == quote) {
                    MXml_Advance(p);
                }
            } else {
                MXml_SkipWord(p, FALSE);
                token.value = MStrViewMakeP(start, (u32)(p->cur - start));
            }
        }
        return token;
    }

    const char* textStart = p->cur;
    MXml_SkipWS(p);

    if (MXml_Peek(p) == '\0') {
        token.type = MXmlTokenType_EOF;
        return token;
    }

    if (MXml_Peek(p) == '<') {
        MXml_Advance(p); // skip '<'
        if (MXml_Peek(p) == '?') {
            MXml_Advance(p);
            token.type = MXmlTokenType_DECLARATION;
            const char* start = p->cur;
            while (MXml_Peek(p) && !(MXml_Peek(p) == '?' && MXml_PeekAt(p, 1) == '>')) {
                MXml_Advance(p);
            }
            token.value = MStrViewMakeP(start, (u32)(p->cur - start));
            if (MXml_Peek(p)) {
                MXml_Advance(p); // skip '?'
                MXml_Advance(p); // skip '>'
            }
            return token;
        }

        if (MXml_Peek(p) == '!') {
            MXml_Advance(p);
            if (MXml_Peek(p) == '-' && MXml_PeekAt(p, 1) == '-') {
                MXml_Advance(p); MXml_Advance(p);
                token.type = MXmlTokenType_COMMENT;
                const char* start = p->cur;
                while (MXml_Peek(p) && !(MXml_Peek(p) == '-' && MXml_PeekAt(p, 1) == '-' && MXml_PeekAt(p, 2) == '>')) {
                    MXml_Advance(p);
                }
                token.value = MStrViewMakeP(start, (u32)(p->cur - start));
                if (MXml_Peek(p)) {
                    MXml_Advance(p); MXml_Advance(p); MXml_Advance(p);
                }
                return token;
            }
        }

        if (MXml_Peek(p) == '/') {
            MXml_Advance(p);
            token.type = MXmlTokenType_TAG_CLOSE;
            const char* start = p->cur;
            while (MXml_Peek(p) && MXml_Peek(p) != '>') {
                MXml_Advance(p);
            }
            token.name = MStrViewMakeP(start, (u32)(p->cur - start));
            if (MXml_Peek(p) == '>') {
                MXml_Advance(p);
            }
            return token;
        }

        token.type = MXmlTokenType_TAG_START;
        const char* start = p->cur;
        MXml_SkipWord(p, FALSE);
        token.name = MStrViewMakeP(start, (u32)(p->cur - start));
        p->state = MXmlState_IN_TAG;
        return token;
    }

    token.type = MXmlTokenType_TEXT;
    while (MXml_Peek(p) && MXml_Peek(p) != '<') {
        MXml_Advance(p);
    }
    token.value = MStrViewMakeP(textStart, (u32)(p->cur - textStart));
    return token;
}

