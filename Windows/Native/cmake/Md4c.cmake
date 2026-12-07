set(md4c_upstream_c "${md4c_source}/src/md4c.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${md4c_upstream_c}")
file(SHA256 "${md4c_upstream_c}" md4c_hash)
if(NOT md4c_hash STREQUAL "b9102e0ddfdfd494fdda903f79c554ffaab7e87b4eeb85b4c113057dee3e0728")
    message(FATAL_ERROR "The Markdown table continuation extension requires the pinned MD4C source.")
endif()
file(READ "${md4c_upstream_c}" md4c_code)

# The default parser is unchanged. The app can supply a validated table end when an HTML
# block reaches a blank line, using the same container rules as ordinary Markdown lines.
string(REPLACE "    int html_block_type;    /* For checking closing raw HTML condition. */"
    [=[    int html_block_type;    /* For checking closing raw HTML condition. */
    MD_OFFSET (*html_continuation_end)(MD_OFFSET, void*);
    OFF html_continue_until;
    OFF html_scan_budget;]=] md4c_code "${md4c_code}")

set(md4c_prefix_begin [=[    line->indent = md_line_indentation(ctx, total_indent, off, &off);
    total_indent += line->indent;
    line->beg = off;
]=])
set(md4c_prefix_end [=[    while(true) {
        /* Check whether we are fenced code continuation. */]=])
string(FIND "${md4c_code}" "${md4c_prefix_begin}" md4c_prefix_start)
string(FIND "${md4c_code}" "${md4c_prefix_end}" md4c_prefix_stop)
math(EXPR md4c_prefix_length "${md4c_prefix_stop} - ${md4c_prefix_start}")
string(SUBSTRING "${md4c_code}" ${md4c_prefix_start} ${md4c_prefix_length} md4c_prefix)
string(REPLACE [=[        if(n_brothers + n_children == 0) {
            while(n_parents < ctx->n_containers  &&  ctx->containers[n_parents].ch != _T('>'))
                n_parents++;
        }]=] [=[        while(n_parents < ctx->n_containers  &&  ctx->containers[n_parents].ch != _T('>'))
            n_parents++;]=] md4c_prefix_body "${md4c_prefix}")
string(REPLACE "${md4c_prefix}" [=[    n_parents = md_match_line_parents(ctx, &off, &total_indent, line);

]=] md4c_code "${md4c_code}")

set(md4c_helpers [=[static int
md_match_line_parents(MD_CTX* ctx, OFF* position, unsigned* indent, MD_LINE_ANALYSIS* line)
{
    OFF off = *position;
    unsigned total_indent = 0;
    int n_parents = 0;

@md4c_prefix_body@    *position = off;
    *indent = total_indent;
    return n_parents;
}

static int
md_continue_blank_html_line(MD_CTX* ctx, OFF beg)
{
    OFF end, line_start;

    if(beg < ctx->html_continue_until)
        return true;
    if(ctx->html_continuation_end == NULL)
        return false;
    end = ctx->html_continuation_end(beg, ctx->userdata);
    if(end <= beg || end > ctx->size || end - beg > ctx->html_scan_budget)
        return false;
    for(line_start = beg; line_start < end;) {
        MD_LINE_ANALYSIS line;
        OFF off = line_start;
        unsigned indent;
        if(md_match_line_parents(ctx, &off, &indent, &line) != ctx->n_containers)
            return false;
        while(off < end && !ISNEWLINE(off))
            off++;
        if(off < end && CH(off) == _T('\r'))
            off++;
        if(off < end && CH(off) == _T('\n'))
            off++;
        ctx->html_scan_budget -= off - line_start;
        line_start = off;
    }

    ctx->html_continue_until = end;
    return true;
}

]=])
string(CONFIGURE "${md4c_helpers}" md4c_helpers @ONLY)
set(md4c_line_analysis "/* Analyze type of the line and find some its properties.")
string(REPLACE "${md4c_line_analysis}" "${md4c_helpers}${md4c_line_analysis}" md4c_code "${md4c_code}")
string(REPLACE "                html_block_type = md_is_html_block_end_condition(ctx, off, &off);"
    [=[                html_block_type = md_is_html_block_end_condition(ctx, off, &off);
                if((html_block_type == 6 || html_block_type == 7) && md_continue_blank_html_line(ctx, beg))
                    html_block_type = 0;]=] md4c_code "${md4c_code}")
string(REPLACE "md_parse(const MD_CHAR* text, MD_SIZE size, const MD_PARSER* parser, void* userdata)"
    [=[easymarkdown_md_parse(const MD_CHAR* text, MD_SIZE size, const MD_PARSER* parser, void* userdata,
                      MD_OFFSET (*html_continuation_end)(MD_OFFSET, void*))]=] md4c_code "${md4c_code}")
string(REPLACE "    ctx.userdata = userdata;" [=[    ctx.userdata = userdata;
    ctx.html_continuation_end = html_continuation_end;
    ctx.html_scan_budget = size;]=] md4c_code "${md4c_code}")
string(APPEND md4c_code [=[
int
md_parse(const MD_CHAR* text, MD_SIZE size, const MD_PARSER* parser, void* userdata)
{
    return easymarkdown_md_parse(text, size, parser, userdata, NULL);
}
]=])

set(md4c_native_c "${CMAKE_CURRENT_BINARY_DIR}/generated/md4c.c")
file(CONFIGURE OUTPUT "${md4c_native_c}" CONTENT "${md4c_code}" @ONLY NEWLINE_STYLE LF)
