// SPDX-License-Identifier: MIT
#include "pm4_a740/ib_writer.hpp"
#include <cstring>
using namespace nm::pm4;
struct State {uint32_t instrlen, constlen, full, half, branchstack, shared, wgid, localid; bool thread128;};
#define OK(x) do {if ((x) != NM_EMIT_OK) return false;} while (0)
bool m2m_pm4(const State &s, std::vector<uint32_t> *preamble, std::vector<uint32_t> *bind, unsigned *base_at, std::vector<uint32_t> *dispatch, uint32_t lx, uint32_t ly, uint32_t params)
{
    IbLimits lim{}; lim.emit_ib1_preamble = true; lim.chip_id = 0x43050a01;
    IbWriter w(lim);
    OK(w.ensure_budget(2048, 1, 1, 0));
    const size_t a = w.word_count();
    *preamble = std::vector<uint32_t>(w.scratch_words().begin(), w.scratch_words().begin() + a);
    OK(w.emit_pkt7(CP_WAIT_FOR_IDLE, nullptr, 0));
    PersistentComputeState c{}; c.valid = true; c.shader_va = 0x1234567800ull; c.constlen_vec4s = s.constlen; c.full_regs = s.full; c.half_regs = s.half;
    c.branchstack = s.branchstack; c.instrlen = s.instrlen; c.thread128 = s.thread128; c.shared_size_blocks = s.shared;
    c.bindless_tex = c.bindless_samp = c.bindless_uav = c.bindless_ubo = false; c.ntex = c.nsamp = c.nuav = 0;
    c.local_id_regid = s.localid; c.linear_local_id_regid = 0xfc; c.wgid_constid = s.wgid; c.wgsize_constid = c.wgoffset_constid = 0xfc;
    c.wg_rast_z_first = true; c.wg_tile_width = 4; c.wg_tile_height = 3; c.workitem_rast_tiled = false;
    const size_t p = w.word_count();
    OK(w.emit_compute_pipeline_state(c));
    // Shader preload, as Mesa's cs_program_emit: CP_LOAD_STATE6 of the instructions from the same address.
    const auto ls = CP_LOAD_STATE6_0(.dst_off = 0, .state_type = ST6_SHADER, .state_src = SS6_INDIRECT, .state_block = SB6_CS_SHADER,
                                     .num_unit = s.instrlen < 127 ? s.instrlen : 127);
    const uint32_t pre[3] = {uint32_t(ls.value), 0x34567800u, 0x12u}; OK(w.emit_pkt7(CP_LOAD_STATE6_FRAG, pre, 3));
    bind->assign(w.scratch_words().begin() + p, w.scratch_words().end());
    *base_at = 0; for (size_t i = 0; i + 2 < bind->size(); ++i) if ((*bind)[i] == 0x34567800u && (*bind)[i + 2] == 0x12u) {*base_at = unsigned(i); break;}
    if (!*base_at) return false;
    const size_t d = w.word_count();
    const auto cs = CP_LOAD_STATE6_0(.dst_off = 0, .state_type = ST6_CONSTANTS, .state_src = SS6_DIRECT, .state_block = SB6_CS_SHADER, .num_unit = params / 4);
    std::vector<uint32_t> k(3 + params, 0); k[0] = uint32_t(cs.value); OK(w.emit_pkt7(CP_LOAD_STATE6_FRAG, k.data(), uint32_t(k.size())));
    const uint32_t marker = uint32_t(A6XX_CP_SET_MARKER_0_MODE(RM6_COMPUTE)); OK(w.emit_pkt7(CP_SET_MARKER, &marker, 1));
    const auto n0 = SP_CS_NDRANGE_0(A7XX, .kerneldim = 3, .localsizex = lx - 1, .localsizey = ly - 1, .localsizez = 0);
    const uint32_t nd[7] = {uint32_t(n0.value), 0xaaaa0001u, 0, 0xaaaa0002u, 0, 1, 0}; OK(w.emit_pkt4(n0.reg, nd, 7));
    OK(w.emit_reg32(SP_CS_NDRANGE_7(A7XX, .localsizex = lx - 1, .localsizey = ly - 1, .localsizez = 0)));
    const uint32_t ex[4] = {0, 0xaaaa0003u, 0xaaaa0004u, 1}; OK(w.emit_pkt7(CP_EXEC_CS, ex, 4));
    dispatch->assign(w.scratch_words().begin() + d, w.scratch_words().end());
    return true;
}
