/* read-only, zero-allocation device/DSTATE selector for Qualcomm aeo_b BSRC. intentionally
 * never submits votes or executes ACPI methods. */

#include "aeob.h"
#include <string.h>

#define AEOB_HEADER_SIZE 12u

typedef struct aeob_span {
    uint16_t type;
    uint16_t length;
    size_t start;
    size_t payload;
    size_t end;
    size_t next;
} aeob_span_t;

static uint16_t read16(const unsigned char* p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_int(const unsigned char* p, uint16_t length)
{
    uint32_t v = 0;
    unsigned i;
    if (length > 4) {
        for (i = 4; i < length; ++i)
            if (p[i] != 0)
                return UINT32_MAX;
        length = 4;
    }
    for (i = 0; i < length; i++)
        v |= (uint32_t)p[i] << (8u * i);
    return v;
}

static int next_span(const unsigned char* bytes, size_t limit, size_t* cursor, aeob_span_t* s)
{
    size_t remaining, pad;
    if (!cursor || !s || *cursor > limit)
        return 0;
    remaining = limit - *cursor;
    if (remaining < 4u)
        return 0;
    s->start = *cursor;
    s->type = read16(bytes + *cursor);
    s->length = read16(bytes + *cursor + 2u);
    s->payload = *cursor + 4u;
    pad = s->length < 4u ? 4u : s->length;
    if (pad > limit - s->payload)
        return 0;
    s->end = s->payload + s->length;
    s->next = s->payload + pad;
    *cursor = s->next;
    return 1;
}

static int is_text(const unsigned char* b, aeob_span_t s, const char* text)
{
    const size_t n = strlen(text);
    return s.type == 1 && s.length == n + 1u && memcmp(b + s.payload, text, n) == 0 &&
           b[s.payload + n] == 0;
}

static int copy_kind(const unsigned char* b, aeob_span_t s, char* out, size_t cap)
{
    size_t n;
    if (s.type != 1 || s.length < 2 || b[s.end - 1u] != 0)
        return 0;
    n = s.length - 1u;
    if (n >= cap)
        return 0;
    memcpy(out, b + s.payload, n);
    out[n] = 0;
    return 1;
}

static int is_comp_meta_label(const unsigned char* b, aeob_span_t label)
{
    return is_text(b, label, "INIT_FSTATE") || is_text(b, label, "PRELOAD_FSTATE") ||
           is_text(b, label, "ABANDON_FSTATE") || is_text(b, label, "PREPARE_FSTATE");
}

static int is_pset_meta_label(const unsigned char* b, aeob_span_t label)
{
    return is_text(b, label, "PRELOAD_PSTATE") || is_text(b, label, "PREPARE_PSTATE") ||
           is_text(b, label, "ABANDON_PSTATE") || is_text(b, label, "CRASHDUMP_PSTATE") ||
           is_text(b, label, "INIT_PSTATE");
}

static int valid_meta_section(const unsigned char* b, aeob_span_t section, size_t pos)
{
    aeob_span_t val;
    if (pos == section.end)
        return 1;
    if (!next_span(b, section.end, &pos, &val) || val.type != 0u ||
        (val.length != 2u && val.length != 4u && val.length != 8u))
        return 0;
    return pos == section.end;
}

static aeob_status_t enumerate_action_item(const unsigned char* b, aeob_span_t action,
                                           aeob_action_visitor_t visit, void* ctx,
                                           uint32_t* actions)
{
    aeob_span_t kind, params;
    aeob_action_t entry;
    size_t pos;
    if (action.type != 3)
        return AEO_B_INVALID;
    pos = action.payload;
    if (!next_span(b, action.end, &pos, &kind))
        return AEO_B_INVALID;
    memset(&entry, 0, sizeof(entry));
    if (!copy_kind(b, kind, entry.kind, sizeof(entry.kind)))
        return AEO_B_INVALID;
    if (pos == action.end) {
        if (strcmp(entry.kind, "PSTATE_SAVE") != 0 && strcmp(entry.kind, "PSTATE_RESTORE") != 0)
            return AEO_B_INVALID;
        entry.arguments = b + action.end;
        entry.argument_bytes = 0u;
    } else {
        if (!next_span(b, action.end, &pos, &params) || params.type != 3 || pos != action.end)
            return AEO_B_INVALID;
        entry.arguments = b + params.payload;
        entry.argument_bytes = (uint32_t)params.length;
    }
    if (visit && !visit(&entry, ctx))
        return AEO_B_CALLBACK_ERROR;
    ++(*actions);
    return AEO_B_OK;
}

/* phase_mode: 0 = ENTER/flat, 1 = EXIT only, 2 = ENTER+EXIT. */
static aeob_status_t enumerate_actions_phase(const unsigned char* b, aeob_span_t state,
                                             int phase_mode, aeob_action_visitor_t visit, void* ctx,
                                             uint32_t* cnt)
{
    size_t cur = state.payload;
    aeob_span_t e;
    uint32_t actions = 0u, ignored = 0u;
    int saw_phase = 0, saw_direct = 0;

    if (!next_span(b, state.end, &cur, &e) || !next_span(b, state.end, &cur, &e))
        return AEO_B_INVALID;
    while (cur < state.end) {
        aeob_span_t action, first;
        size_t pos;
        if (!next_span(b, state.end, &cur, &action) || action.type != 3)
            return AEO_B_INVALID;
        pos = action.payload;
        if (!next_span(b, action.end, &pos, &first))
            return AEO_B_INVALID;
        if (is_text(b, first, "ENTER") || is_text(b, first, "EXIT")) {
            int is_exit = is_text(b, first, "EXIT");
            int active = (phase_mode == 2) || ((phase_mode == 1) == is_exit);
            if (saw_direct)
                return AEO_B_INVALID;
            saw_phase = 1;
            while (pos < action.end) {
                aeob_span_t sub_action;
                aeob_status_t st;
                if (!next_span(b, action.end, &pos, &sub_action))
                    return AEO_B_INVALID;
                st = enumerate_action_item(b, sub_action, active ? visit : NULL,
                                           active ? ctx : NULL, active ? &actions : &ignored);
                if (st != AEO_B_OK)
                    return st;
            }
        } else {
            aeob_status_t st;
            int active = (phase_mode != 1);
            if (saw_phase)
                return AEO_B_INVALID;
            saw_direct = 1;
            st = enumerate_action_item(b, action, active ? visit : NULL, active ? ctx : NULL,
                                       active ? &actions : &ignored);
            if (st != AEO_B_OK)
                return st;
        }
    }
    *cnt = actions;
    return AEO_B_OK;
}

static aeob_status_t enumerate_actions(const unsigned char* b, aeob_span_t state,
                                       aeob_action_visitor_t visit, void* ctx, uint32_t* cnt)
{
    return enumerate_actions_phase(b, state, 0, visit, ctx, cnt);
}

/* standalone Qualcomm BSRC AeoBs may instead place DEVICE packages directly at output-buf
 * top level. Accept both, but never recursively search inside arbitrary res payloads. */

static int match_dev(const unsigned char* b, aeob_span_t candidate, const char* path)
{
    aeob_span_t kind, name;
    size_t pos;
    if (candidate.type != 3)
        return 0;
    pos = candidate.payload;
    if (!next_span(b, candidate.end, &pos, &kind) || !is_text(b, kind, "DEVICE"))
        return 0;
    if (!next_span(b, candidate.end, &pos, &name))
        return -1;
    /* its meaning is not established, so it is skipped and never relied on. The DSDT and the
     * other peers omit it entirely, so it must stay optional. */

    if (name.type == 0u && (name.length == 2u || name.length == 4u || name.length == 8u)) {
        if (!next_span(b, candidate.end, &pos, &name))
            return -1;
    }
    return is_text(b, name, path) ? 1 : 0;
}

typedef aeob_status_t (*aeob_dev_span_visitor_t)(const unsigned char* b, aeob_span_t dev,
                                                  void* ctx);

static aeob_status_t for_each_matching_dev(const unsigned char* b, size_t size,
                                           const char* acpi_path, aeob_dev_span_visitor_t visit,
                                           void* ctx, uint32_t* dev_matches)
{
    size_t cur = AEOB_HEADER_SIZE;
    aeob_span_t outer;
    uint32_t matches = 0u;
    if (dev_matches)
        *dev_matches = 0u;
    while (cur < size) {
        size_t pos;
        aeob_span_t first;
        int match;
        if (!next_span(b, size, &cur, &outer))
            return AEO_B_INVALID;
        if (outer.type != 3u)
            continue;
        match = match_dev(b, outer, acpi_path);
        if (match < 0)
            return AEO_B_INVALID;
        if (match == 1) {
            aeob_status_t st = visit(b, outer, ctx);
            if (st != AEO_B_OK)
                return st;
            ++matches;
            continue;
        }
        pos = outer.payload;
        if (!next_span(b, outer.end, &pos, &first) || first.type != 3u)
            continue;
        pos = outer.payload;
        while (pos < outer.end) {
            aeob_span_t candidate;
            if (!next_span(b, outer.end, &pos, &candidate) || candidate.type != 3u)
                return AEO_B_INVALID;
            match = match_dev(b, candidate, acpi_path);
            if (match < 0)
                return AEO_B_INVALID;
            if (match == 1) {
                aeob_status_t st = visit(b, candidate, ctx);
                if (st != AEO_B_OK)
                    return st;
                ++matches;
            }
        }
    }
    if (dev_matches)
        *dev_matches = matches;
    return matches ? AEO_B_OK : AEO_B_NOT_FOUND;
}

typedef struct dev_dstate_ctx {
    uint32_t state;
    uint32_t matches;
    aeob_span_t matched_state;
} dev_dstate_ctx_t;

static aeob_status_t visit_dev_d_state_block(const unsigned char* b, aeob_span_t dev, void* vctx)
{
    dev_dstate_ctx_t* c = (dev_dstate_ctx_t*)vctx;
    aeob_span_t top;
    size_t cur = dev.payload;
    if (!next_span(b, dev.end, &cur, &top) || !next_span(b, dev.end, &cur, &top))
        return AEO_B_INVALID;
    while (cur < dev.end) {
        aeob_span_t section, kind, value;
        size_t pos;
        if (!next_span(b, dev.end, &cur, &section))
            return AEO_B_INVALID;
        if (section.type != 3)
            continue;
        pos = section.payload;
        if (!next_span(b, section.end, &pos, &kind) || !is_text(b, kind, "DSTATE"))
            continue;
        if (!next_span(b, section.end, &pos, &value) || value.type != 0 ||
            (value.length != 2u && value.length != 4u && value.length != 8u))
            return AEO_B_INVALID;
        if (read_int(b + value.payload, value.length) == c->state) {
            c->matched_state = section;
            if (++c->matches > 1u)
                return AEO_B_AMBIGUOUS;
        }
    }
    return AEO_B_OK;
}

aeob_status_t aeo_b_visit_dev_d_state(const void* buf, size_t avail_bytes, const char* acpi_path,
                                      uint32_t state, aeob_action_visitor_t visit, void* ctx,
                                      uint32_t* action_cnt)
{
    const unsigned char* b = (const unsigned char*)buf;
    size_t length;
    uint32_t top_cnt = 0;
    aeob_status_t st;
    dev_dstate_ctx_t dctx;
    if (action_cnt)
        *action_cnt = 0;
    if (!buf || !acpi_path || !action_cnt || state > 3u || strlen(acpi_path) < 5u ||
        strlen(acpi_path) > 255u)
        return AEO_B_INVALID;
    st = aeo_b_walk(buf, avail_bytes, NULL, NULL, &top_cnt);
    if (st != AEO_B_OK)
        return st;
    if (top_cnt == 0u)
        return AEO_B_NOT_FOUND;
    length = (size_t)b[4] | ((size_t)b[5] << 8) | ((size_t)b[6] << 16) | ((size_t)b[7] << 24);
    memset(&dctx, 0, sizeof(dctx));
    dctx.state = state;
    st = for_each_matching_dev(b, length, acpi_path, visit_dev_d_state_block, &dctx, NULL);
    if (st != AEO_B_OK)
        return st;
    if (dctx.matches != 1u)
        return AEO_B_NOT_FOUND;
    return enumerate_actions(b, dctx.matched_state, visit, ctx, action_cnt);
}

typedef struct comp_find_ctx {
    uint32_t comp_arg;
    uint32_t matches;
    aeob_span_t comp;
} comp_find_ctx_t;

static aeob_status_t find_comp_in_dev_block(const unsigned char* b, aeob_span_t dev, void* vctx)
{
    comp_find_ctx_t* c = (comp_find_ctx_t*)vctx;
    aeob_span_t outer;
    size_t cur = dev.payload;
    if (!next_span(b, dev.end, &cur, &outer) || !next_span(b, dev.end, &cur, &outer))
        return AEO_B_INVALID;
    while (cur < dev.end) {
        size_t pos;
        aeob_span_t section, label, number;
        if (!next_span(b, dev.end, &cur, &section))
            return AEO_B_INVALID;
        if (section.type != 3u)
            continue;
        pos = section.payload;
        if (!next_span(b, section.end, &pos, &label))
            return AEO_B_INVALID;
        if (!is_text(b, label, "COMPONENT"))
            continue;
        if (!next_span(b, section.end, &pos, &number) || number.type != 0u ||
            (number.length != 2u && number.length != 4u && number.length != 8u))
            return AEO_B_INVALID;
        if (read_int(b + number.payload, number.length) == c->comp_arg) {
            c->comp = section;
            if (++c->matches > 1u)
                return AEO_B_AMBIGUOUS;
        }
    }
    return AEO_B_OK;
}

/* the caller must not use a successful parse as authorization to take PEP ownership or
 * vote hardware. */

aeob_status_t aeo_b_visit_comp_f_state_phase(const void* buf, size_t avail_bytes,
                                             const char* acpi_path, uint32_t comp_arg,
                                             uint32_t fstate, int phase_mode,
                                             aeob_action_visitor_t visit, void* ctx,
                                             uint32_t* action_cnt)
{
    const unsigned char* b = (const unsigned char*)buf;
    aeob_span_t outer, comp = {0}, selected = {0};
    aeob_status_t status;
    size_t size, cur;
    uint32_t top_cnt = 0;
    unsigned state_matches = 0;
    comp_find_ctx_t find_ctx;
    if (action_cnt)
        *action_cnt = 0;
    if (!b || !acpi_path || !action_cnt || comp_arg >= 32u || fstate >= 32u ||
        phase_mode < 0 || phase_mode > 2 || strlen(acpi_path) < 5u || strlen(acpi_path) > 255u)
        return AEO_B_INVALID;
    status = aeo_b_walk(buf, avail_bytes, NULL, NULL, &top_cnt);
    if (status != AEO_B_OK)
        return status;
    if (top_cnt == 0u)
        return AEO_B_NOT_FOUND;
    size = (size_t)b[4] | ((size_t)b[5] << 8) | ((size_t)b[6] << 16) | ((size_t)b[7] << 24);
    memset(&find_ctx, 0, sizeof(find_ctx));
    find_ctx.comp_arg = comp_arg;
    status = for_each_matching_dev(b, size, acpi_path, find_comp_in_dev_block, &find_ctx, NULL);
    if (status != AEO_B_OK)
        return status;
    if (find_ctx.matches != 1u)
        return AEO_B_NOT_FOUND;
    comp = find_ctx.comp;
    cur = comp.payload;
    if (!next_span(b, comp.end, &cur, &outer) || !next_span(b, comp.end, &cur, &outer))
        return AEO_B_INVALID;
    while (cur < comp.end) {
        size_t pos;
        aeob_span_t section, label, number;
        if (!next_span(b, comp.end, &cur, &section))
            return AEO_B_INVALID;
        if (section.type != 3u)
            continue;
        pos = section.payload;
        if (!next_span(b, section.end, &pos, &label))
            return AEO_B_INVALID;
        if (!is_text(b, label, "FSTATE"))
            continue;
        if (!next_span(b, section.end, &pos, &number) || number.type != 0u ||
            (number.length != 2u && number.length != 4u && number.length != 8u))
            return AEO_B_INVALID;
        if (read_int(b + number.payload, number.length) == fstate) {
            selected = section;
            if (++state_matches > 1u)
                return AEO_B_AMBIGUOUS;
        }
    }
    if (state_matches != 1u)
        return AEO_B_NOT_FOUND;
    return enumerate_actions_phase(b, selected, phase_mode, visit, ctx, action_cnt);
}

aeob_status_t aeo_b_visit_comp_f_state(const void* buf, size_t avail_bytes, const char* acpi_path,
                                       uint32_t comp_arg, uint32_t fstate,
                                       aeob_action_visitor_t visit, void* ctx, uint32_t* action_cnt)
{
    return aeo_b_visit_comp_f_state_phase(buf, avail_bytes, acpi_path, comp_arg, fstate, 0, visit,
                                          ctx, action_cnt);
}

/* never confuse PSTATE with a CPU OPP, a DSTATE, or an FSTATE transition. */

aeob_status_t aeo_b_visit_comp_p_state(const void* buf, size_t avail_bytes, const char* acpi_path,
                                       uint32_t comp_arg, uint32_t set_id, uint32_t pstate,
                                       aeob_action_visitor_t visit, void* ctx, uint32_t* action_cnt)
{
    const unsigned char* b = (const unsigned char*)buf;
    aeob_span_t outer, comp = {0}, selected_set = {0}, selected_state = {0};
    aeob_status_t status;
    size_t size, cur;
    uint32_t top_cnt = 0;
    unsigned set_matches = 0, state_matches = 0;
    comp_find_ctx_t find_ctx;

    int bare_set = 0;
    if (action_cnt)
        *action_cnt = 0;
    if (!b || !acpi_path || !action_cnt || comp_arg >= 32u || set_id >= 32u || pstate >= 128u ||
        strlen(acpi_path) < 5u || strlen(acpi_path) > 255u)
        return AEO_B_INVALID;
    status = aeo_b_walk(buf, avail_bytes, NULL, NULL, &top_cnt);
    if (status != AEO_B_OK)
        return status;
    if (top_cnt == 0u)
        return AEO_B_NOT_FOUND;
    size = (size_t)b[4] | ((size_t)b[5] << 8) | ((size_t)b[6] << 16) | ((size_t)b[7] << 24);
    memset(&find_ctx, 0, sizeof(find_ctx));
    find_ctx.comp_arg = comp_arg;
    status = for_each_matching_dev(b, size, acpi_path, find_comp_in_dev_block, &find_ctx, NULL);
    if (status != AEO_B_OK)
        return status;
    if (find_ctx.matches != 1u)
        return AEO_B_NOT_FOUND;
    comp = find_ctx.comp;
    cur = comp.payload;
    if (!next_span(b, comp.end, &cur, &outer) || !next_span(b, comp.end, &cur, &outer))
        return AEO_B_INVALID;
    while (cur < comp.end) {
        aeob_span_t section, label, number;
        size_t pos;
        if (!next_span(b, comp.end, &cur, &section) || section.type != 3u)
            return AEO_B_INVALID;
        pos = section.payload;
        if (!next_span(b, section.end, &pos, &label))
            return AEO_B_INVALID;
        if (!is_text(b, label, "PSTATE_SET"))
            continue;
        if (!next_span(b, section.end, &pos, &number) || number.type != 0u ||
            (number.length != 2u && number.length != 4u && number.length != 8u))
            return AEO_B_INVALID;
        if (read_int(b + number.payload, number.length) == set_id) {
            selected_set = section;
            if (++set_matches > 1u)
                return AEO_B_AMBIGUOUS;
        }
    }
    if (set_matches != 1u) {

        if (set_matches != 0u || set_id != 0u)
            return AEO_B_NOT_FOUND;
        selected_set = comp;
        bare_set = 1;
    }
    cur = selected_set.payload;
    if (!next_span(b, selected_set.end, &cur, &outer) ||
        !next_span(b, selected_set.end, &cur, &outer))
        return AEO_B_INVALID;
    while (cur < selected_set.end) {
        aeob_span_t section, label, number;
        size_t pos;
        if (!next_span(b, selected_set.end, &cur, &section))
            return AEO_B_INVALID;
        if (section.type != 3u) {
            if (bare_set)
                continue;
            return AEO_B_INVALID;
        }
        pos = section.payload;
        if (!next_span(b, section.end, &pos, &label))
            return AEO_B_INVALID;
        if (!is_text(b, label, "PSTATE")) {
            if (is_pset_meta_label(b, label)) {
                if (!valid_meta_section(b, section, pos))
                    return AEO_B_INVALID;
                continue;
            }
            if (bare_set)
                continue;
            return AEO_B_INVALID;
        }
        if (!next_span(b, section.end, &pos, &number) || number.type != 0u ||
            (number.length != 2u && number.length != 4u && number.length != 8u))
            return AEO_B_INVALID;
        if (read_int(b + number.payload, number.length) == pstate) {
            selected_state = section;
            if (++state_matches > 1u)
                return AEO_B_AMBIGUOUS;
        }
    }
    if (state_matches != 1u)
        return AEO_B_NOT_FOUND;
    return enumerate_actions(b, selected_state, visit, ctx, action_cnt);
}

/* a component on an otherwise d0/d3-only device must still block ownership. */

typedef struct comp_inventory_ctx {
    uint32_t components;
    uint32_t crashdump;
    uint32_t collected_f_states[32];
    uint32_t collected_p_states[32];
} comp_inventory_ctx_t;

static aeob_status_t inventory_dev_block(const unsigned char* b, aeob_span_t dev, void* vctx)
{
    comp_inventory_ctx_t* ictx = (comp_inventory_ctx_t*)vctx;
    aeob_span_t top;
    size_t cur = dev.payload;
    uint32_t bare_states[4] = {0}, bare_seen = 0u;
    if (!next_span(b, dev.end, &cur, &top) || !next_span(b, dev.end, &cur, &top))
        return AEO_B_INVALID;
    while (cur < dev.end) {
        aeob_span_t section, kind, id;
        size_t pos, sub;
        uint32_t comp, states = 0, psets = 0;
        if (!next_span(b, dev.end, &cur, &section))
            return AEO_B_INVALID;
        if (section.type != 3u)
            continue;
        pos = section.payload;
        if (!next_span(b, section.end, &pos, &kind))
            return AEO_B_INVALID;
        if (is_text(b, kind, "CRASHDUMP_DSTATE")) {
            uint32_t state;
            if (ictx->crashdump != UINT32_MAX || !next_span(b, section.end, &pos, &id) ||
                id.type != 0u || (id.length != 2u && id.length != 4u && id.length != 8u) ||
                pos != section.end)
                return AEO_B_INVALID;
            state = read_int(b + id.payload, id.length);
            if (state > 3u)
                return AEO_B_INVALID;
            ictx->crashdump = state;
            continue;
        }
        if (!is_text(b, kind, "COMPONENT"))
            continue;
        if (!next_span(b, section.end, &pos, &id) || id.type != 0u ||
            (id.length != 2u && id.length != 4u && id.length != 8u))
            return AEO_B_INVALID;
        comp = read_int(b + id.payload, id.length);
        if (comp >= 32u || (ictx->components & (1u << comp)))
            return AEO_B_AMBIGUOUS;
        memset(bare_states, 0, sizeof(bare_states));
        bare_seen = 0u;
        while (pos < section.end) {
            aeob_span_t fs, label, num;
            uint32_t state, n = 0;
            int bare;
            if (!next_span(b, section.end, &pos, &fs) || fs.type != 3u)
                return AEO_B_INVALID;
            sub = fs.payload;
            if (!next_span(b, fs.end, &sub, &label))
                return AEO_B_INVALID;

            /* discovery carries a res identity, not explicit state selectors. The clock-discovery
             * owner resolves its BSP freq catalog separately. */

            if (is_text(b, label, "DISCOVERABLE_PSTATE")) {
                aeob_span_t how, res;
                if (!next_span(b, fs.end, &sub, &how) || !is_text(b, how, "CLOCK") ||
                    !next_span(b, fs.end, &sub, &res) || res.type != 1u || res.length < 2u ||
                    res.length > 128u || b[res.end - 1u] != 0u || sub < fs.end)
                    return AEO_B_INVALID;
                continue;
            }
            if (is_comp_meta_label(b, label) || is_pset_meta_label(b, label)) {
                if (!valid_meta_section(b, fs, sub))
                    return AEO_B_INVALID;
                continue;
            }
            bare = is_text(b, label, "PSTATE");
            if (!bare && !is_text(b, label, "FSTATE") && !is_text(b, label, "PSTATE_SET"))
                return AEO_B_INVALID;
            if (!next_span(b, fs.end, &sub, &num) || num.type != 0u ||
                (num.length != 2u && num.length != 4u && num.length != 8u))
                return AEO_B_INVALID;
            state = read_int(b + num.payload, num.length);
            if ((bare && state >= 128u) || (!bare && state >= 32u))
                return AEO_B_AMBIGUOUS;
            if (bare) {

                if (psets & 1u)
                    return AEO_B_AMBIGUOUS;
                if (bare_states[state >> 5] & (1u << (state & 31u)))
                    return AEO_B_AMBIGUOUS;

                if (enumerate_actions_phase(b, fs, 2, NULL, NULL, &n) != AEO_B_OK)
                    return AEO_B_INVALID;
                bare_states[state >> 5] |= 1u << (state & 31u);
                bare_seen = 1u;
            } else if (is_text(b, label, "FSTATE")) {
                if (states & (1u << state))
                    return AEO_B_AMBIGUOUS;
                if (enumerate_actions_phase(b, fs, 2, NULL, NULL, &n) != AEO_B_OK)
                    return AEO_B_INVALID;
                states |= 1u << state;
            } else {
                uint32_t pstate_ids[4] = {0}, any_pstate = 0u;
                if (psets & (1u << state))
                    return AEO_B_AMBIGUOUS;
                while (sub < fs.end) {
                    aeob_span_t one, pname, pnumber;
                    size_t x;
                    uint32_t pnumber_value;
                    if (!next_span(b, fs.end, &sub, &one) || one.type != 3u)
                        return AEO_B_INVALID;
                    x = one.payload;
                    if (!next_span(b, one.end, &x, &pname))
                        return AEO_B_INVALID;
                    if (is_pset_meta_label(b, pname)) {
                        if (!valid_meta_section(b, one, x))
                            return AEO_B_INVALID;
                        continue;
                    }
                    if (!is_text(b, pname, "PSTATE") ||
                        !next_span(b, one.end, &x, &pnumber) || pnumber.type != 0u ||
                        (pnumber.length != 2u && pnumber.length != 4u && pnumber.length != 8u))
                        return AEO_B_INVALID;
                    pnumber_value = read_int(b + pnumber.payload, pnumber.length);
                    if (pnumber_value >= 128u ||
                        (pstate_ids[pnumber_value >> 5] & (1u << (pnumber_value & 31u))))
                        return AEO_B_AMBIGUOUS;
                    if (enumerate_actions_phase(b, one, 2, NULL, NULL, &n) != AEO_B_OK)
                        return AEO_B_INVALID;
                    pstate_ids[pnumber_value >> 5] |= 1u << (pnumber_value & 31u);
                    any_pstate = 1u;
                }
                if (!any_pstate)
                    return AEO_B_INVALID;
                if (state == 0u && bare_seen)
                    return AEO_B_AMBIGUOUS;
                psets |= 1u << state;
            }
        }
        if (bare_seen)
            psets |= 1u;
        if (!states && !psets)
            return AEO_B_INVALID;
        ictx->components |= 1u << comp;
        ictx->collected_f_states[comp] = states;
        ictx->collected_p_states[comp] = psets;
    }
    return AEO_B_OK;
}

aeob_status_t aeo_b_inventory_dev_components(const void* buf, size_t avail_bytes,
                                             const char* acpi_path, uint32_t* comp_mask,
                                             uint32_t comp_f_states[32],
                                             uint32_t comp_pstate_sets[32],
                                             uint32_t* crashdump_state)
{
    const unsigned char* b = (const unsigned char*)buf;
    aeob_status_t st;
    size_t length;
    uint32_t top_cnt = 0;
    comp_inventory_ctx_t ictx;
    if (comp_mask)
        *comp_mask = 0;
    if (comp_f_states)
        memset(comp_f_states, 0, 32u * sizeof(uint32_t));
    if (comp_pstate_sets)
        memset(comp_pstate_sets, 0, 32u * sizeof(uint32_t));
    if (crashdump_state)
        *crashdump_state = UINT32_MAX;
    if (!b || !acpi_path || !comp_mask || !comp_f_states || !comp_pstate_sets || !crashdump_state ||
        strlen(acpi_path) < 5u || strlen(acpi_path) > 255u)
        return AEO_B_INVALID;
    st = aeo_b_walk(buf, avail_bytes, NULL, NULL, &top_cnt);
    if (st != AEO_B_OK)
        return st;
    if (top_cnt == 0u)
        return AEO_B_NOT_FOUND;
    length = (size_t)b[4] | ((size_t)b[5] << 8) | ((size_t)b[6] << 16) | ((size_t)b[7] << 24);
    memset(&ictx, 0, sizeof(ictx));
    ictx.crashdump = UINT32_MAX;
    st = for_each_matching_dev(b, length, acpi_path, inventory_dev_block, &ictx, NULL);
    if (st != AEO_B_OK)
        return st;
    memcpy(comp_f_states, ictx.collected_f_states, sizeof(ictx.collected_f_states));
    memcpy(comp_pstate_sets, ictx.collected_p_states, sizeof(ictx.collected_p_states));
    *comp_mask = ictx.components;
    *crashdump_state = ictx.crashdump;
    return AEO_B_OK;
}

static int read_dev_path(const unsigned char* b, aeob_span_t candidate, char path[256])
{
    aeob_span_t kind, name;
    size_t pos, i;
    if (candidate.type != 3u)
        return 0;
    pos = candidate.payload;
    if (!next_span(b, candidate.end, &pos, &kind) || !is_text(b, kind, "DEVICE"))
        return 0;
    if (!next_span(b, candidate.end, &pos, &name))
        return -1;
    /* both must accept it: the device inventory selects with match_dev and the path list reads
     * it here, so widening only one makes the desc fail later. */

    if (name.type == 0u && (name.length == 2u || name.length == 4u || name.length == 8u)) {
        if (!next_span(b, candidate.end, &pos, &name))
            return -1;
    }
    if (name.type != 1u || name.length < 6u || name.length > 256u || b[name.payload] != '\\' ||
        b[name.end - 1u] != 0u)
        return -1;
    for (i = 0; i + 1u < name.length; ++i)
        if (b[name.payload + i] == 0u)
            return -1;
    memcpy(path, b + name.payload, name.length);
    return 1;
}

static int add_dev_path(char* paths, uint32_t capacity, uint32_t* cnt, const char name[256])
{
    uint32_t i;
    for (i = 0; i < *cnt; ++i)
        if (!strcmp(paths + i * 256u, name))
            return 1;
    if (*cnt >= capacity)
        return 0;
    memcpy(paths + *cnt * 256u, name, strlen(name) + 1u);
    ++*cnt;
    return 1;
}

aeob_status_t aeo_b_list_dev_paths(const void* buf, size_t avail_bytes, char* paths,
                                   uint32_t capacity, uint32_t* cnt)
{
    const unsigned char* b = (const unsigned char*)buf;
    aeob_status_t st;
    aeob_span_t top;
    uint32_t found = 0;
    size_t length, cur;
    if (cnt)
        *cnt = 0;
    if (!buf || !paths || !capacity || capacity > 32u || !cnt)
        return AEO_B_INVALID;
    uint32_t top_cnt = 0;
    st = aeo_b_walk(buf, avail_bytes, NULL, NULL, &top_cnt);
    if (st != AEO_B_OK)
        return st;
    if (top_cnt == 0u)
        return AEO_B_OK;
    length = (size_t)b[4] | ((size_t)b[5] << 8) | ((size_t)b[6] << 16) | ((size_t)b[7] << 24);
    cur = AEOB_HEADER_SIZE;
    while (cur < length) {
        int match;
        char name[256] = {0};
        size_t pos;
        aeob_span_t first;
        if (!next_span(b, length, &cur, &top))
            return AEO_B_INVALID;
        if (top.type != 3u)
            continue;
        match = read_dev_path(b, top, name);
        if (match < 0 || (match == 1 && !add_dev_path(paths, capacity, &found, name)))
            return AEO_B_INVALID;
        if (match == 1)
            continue;
        pos = top.payload;
        if (!next_span(b, top.end, &pos, &first) || first.type != 3u)
            continue;
        pos = top.payload;
        while (pos < top.end) {
            aeob_span_t child;
            if (!next_span(b, top.end, &pos, &child) || child.type != 3u)
                return AEO_B_INVALID;
            memset(name, 0, sizeof(name));
            match = read_dev_path(b, child, name);
            if (match < 0 || (match == 1 && !add_dev_path(paths, capacity, &found, name)))
                return AEO_B_INVALID;
        }
    }
    *cnt = found;
    return AEO_B_OK;
}

aeob_status_t aeo_b_discover_comp_clock(const void* buf, size_t avail_bytes, const char* acpi_path,
                                        uint32_t comp_arg, char clock_name[128])
{
    const unsigned char* b = buf;
    aeob_span_t outer, comp = {0};
    aeob_status_t status;
    size_t size, cur;
    unsigned discoveries = 0;
    uint32_t mask, fs[32], ps[32], crash;
    uint32_t top_cnt = 0;
    comp_find_ctx_t find_ctx;
    if (!clock_name)
        return AEO_B_INVALID;
    clock_name[0] = 0;
    if (comp_arg >= 32u)
        return AEO_B_INVALID;
    status = aeo_b_inventory_dev_components(buf, avail_bytes, acpi_path, &mask, fs, ps, &crash);
    if (status != AEO_B_OK)
        return status;
    status = aeo_b_walk(buf, avail_bytes, NULL, NULL, &top_cnt);
    if (status != AEO_B_OK)
        return status;
    if (top_cnt == 0u)
        return AEO_B_NOT_FOUND;
    size = (size_t)b[4] | ((size_t)b[5] << 8) | ((size_t)b[6] << 16) | ((size_t)b[7] << 24);
    memset(&find_ctx, 0, sizeof(find_ctx));
    find_ctx.comp_arg = comp_arg;
    status = for_each_matching_dev(b, size, acpi_path, find_comp_in_dev_block, &find_ctx, NULL);
    if (status != AEO_B_OK)
        return status;
    if (find_ctx.matches != 1u)
        return AEO_B_NOT_FOUND;
    comp = find_ctx.comp;

    cur = comp.payload;
    if (!next_span(b, comp.end, &cur, &outer) || !next_span(b, comp.end, &cur, &outer))
        return AEO_B_INVALID;
    while (cur < comp.end) {
        aeob_span_t section, label, kind, name;
        size_t pos;
        if (!next_span(b, comp.end, &cur, &section) || section.type != 3u)
            return AEO_B_INVALID;
        pos = section.payload;
        if (!next_span(b, section.end, &pos, &label))
            return AEO_B_INVALID;
        if (!is_text(b, label, "DISCOVERABLE_PSTATE"))
            continue;
        if (++discoveries != 1u) {
            clock_name[0] = 0;
            return AEO_B_AMBIGUOUS;
        }
        if (!next_span(b, section.end, &pos, &kind) || !is_text(b, kind, "CLOCK") ||
            !next_span(b, section.end, &pos, &name) || pos != section.end ||
            !copy_kind(b, name, clock_name, 128u)) {
            clock_name[0] = 0;
            return AEO_B_INVALID;
        }
    }
    return discoveries == 1u ? AEO_B_OK : AEO_B_NOT_FOUND;
}
