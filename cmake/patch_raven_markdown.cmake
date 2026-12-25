if(NOT DEFINED RAVEN_SRC_DIR)
    message(FATAL_ERROR "RAVEN_SRC_DIR is required")
endif()

set(_md_file "${RAVEN_SRC_DIR}/src/widgets/markdown.c")
if(NOT EXISTS "${_md_file}")
    message(WARNING "Raven markdown.c not found at ${_md_file}; skipping wrap patch")
    return()
endif()

file(READ "${_md_file}" _content)
string(FIND "${_content}" "/* zenny:utf8-wrap */" _already_patched)
if(NOT _already_patched EQUAL -1)
    return()
endif()

set(_target "\t\t\tif (width > 0.0f && pen > 0.0f && pen + word_width > width + 0.5f) {
\t\t\t\ty += rvn_md_end_line(layout, line_first, x0, y, width, pen, align, plain.height, plain.base, bases, heights);
\t\t\t\tline_first = md->run_count;
\t\t\t\tpen = 0.0f;
\t\t\t\trun = NULL;
\t\t\t\t/* (the spaces a line was cut on do not start the next one) */
\t\t\t\tif (word_end == at) {
\t\t\t\t\tat = next;
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t}")

set(_replacement "\t\t\t/* zenny:utf8-wrap */
\t\t\tif (width > 0.0f && pen + word_width > width + 0.5f) {
\t\t\t\tif (pen > 0.0f && word_width <= width + 0.5f) {
\t\t\t\t\ty += rvn_md_end_line(layout, line_first, x0, y, width, pen, align, plain.height, plain.base, bases, heights);
\t\t\t\t\tline_first = md->run_count;
\t\t\t\t\tpen = 0.0f;
\t\t\t\t\trun = NULL;
\t\t\t\t\t/* (the spaces a line was cut on do not start the next one) */
\t\t\t\t\tif (word_end == at) {
\t\t\t\t\t\tat = next;
\t\t\t\t\t\tcontinue;
\t\t\t\t\t}
\t\t\t\t} else if (word_end == at) {
\t\t\t\t\tif (pen > 0.0f) {
\t\t\t\t\t\ty += rvn_md_end_line(layout, line_first, x0, y, width, pen, align, plain.height, plain.base, bases, heights);
\t\t\t\t\t\tline_first = md->run_count;
\t\t\t\t\t\tpen = 0.0f;
\t\t\t\t\t\trun = NULL;
\t\t\t\t\t}
\t\t\t\t\tat = next;
\t\t\t\t\tcontinue;
\t\t\t\t} else {
\t\t\t\t\tuint32_t chunk = at;
\t\t\t\t\tfloat chunk_w = 0.0f;
\t\t\t\t\twhile (chunk < word_end) {
\t\t\t\t\t\tuint32_t char_len = 1;
\t\t\t\t\t\tunsigned char lead = (unsigned char)text[chunk];
\t\t\t\t\t\tfloat cw;
\t\t\t\t\t\tif ((lead & 0xE0u) == 0xC0u) char_len = 2;
\t\t\t\t\t\telse if ((lead & 0xF0u) == 0xE0u) char_len = 3;
\t\t\t\t\t\telse if ((lead & 0xF8u) == 0xF0u) char_len = 4;
\t\t\t\t\t\tif (chunk + char_len > word_end) char_len = word_end - chunk;
\t\t\t\t\t\tcw = rvn_text_width(font->font, font->size, text + chunk, (int)char_len);
\t\t\t\t\t\tif (pen + chunk_w + cw > width + 0.5f) break;
\t\t\t\t\t\tchunk_w += cw;
\t\t\t\t\t\tchunk += char_len;
\t\t\t\t\t}
\t\t\t\t\tif (chunk == at && pen > 0.0f) {
\t\t\t\t\t\ty += rvn_md_end_line(layout, line_first, x0, y, width, pen, align, plain.height, plain.base, bases, heights);
\t\t\t\t\t\tline_first = md->run_count;
\t\t\t\t\t\tpen = 0.0f;
\t\t\t\t\t\trun = NULL;
\t\t\t\t\t\tcontinue;
\t\t\t\t\t}
\t\t\t\t\tif (chunk == at) {
\t\t\t\t\t\tuint32_t char_len = 1;
\t\t\t\t\t\tunsigned char lead = (unsigned char)text[chunk];
\t\t\t\t\t\tif ((lead & 0xE0u) == 0xC0u) char_len = 2;
\t\t\t\t\t\telse if ((lead & 0xF0u) == 0xE0u) char_len = 3;
\t\t\t\t\t\telse if ((lead & 0xF8u) == 0xF0u) char_len = 4;
\t\t\t\t\t\tif (chunk + char_len > word_end) char_len = word_end - chunk;
\t\t\t\t\t\tchunk_w = rvn_text_width(font->font, font->size, text + chunk, (int)char_len);
\t\t\t\t\t\tchunk += char_len;
\t\t\t\t\t}
\t\t\t\t\tif (chunk < word_end) {
\t\t\t\t\t\tword_end = chunk;
\t\t\t\t\t\tnext = chunk;
\t\t\t\t\t\tword_width = chunk_w;
\t\t\t\t\t\tfull_width = chunk_w;
\t\t\t\t\t}
\t\t\t\t}
\t\t\t}")

string(FIND "${_content}" "${_target}" _pos)
if(_pos EQUAL -1)
    message(WARNING "Could not match expected wrap block in ${_md_file}; skipping patch")
    return()
endif()

string(REPLACE "${_target}" "${_replacement}" _patched "${_content}")
file(WRITE "${_md_file}" "${_patched}")
message(STATUS "Applied UTF-8/CJK wrap patch to Raven markdown.c")
