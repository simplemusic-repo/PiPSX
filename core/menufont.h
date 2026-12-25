#ifndef PX_MENUFONT_H
#define PX_MENUFONT_H
typedef struct { int at; signed char x, y; unsigned char w, h, advance; } px_glyph;
typedef struct { int height, ascent; const unsigned char *data; const px_glyph *glyph; } px_face;
extern const px_face px_faces[3];       /* small, normal, large */
/* symbols, before the letters */
#define SYM_CROSS "\1"
#define SYM_CIRCLE "\2"
#define SYM_SQUARE "\3"
#define SYM_TRIANGLE "\4"
#define SYM_LEFT "\5"
#define SYM_RIGHT "\6"
#define SYM_UP "\7"
#define SYM_DOWN "\10"
#define SYM_CHECK "\11"
#endif
