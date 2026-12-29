// The commands of a frame, handed to the browser in one call for every few submits. Each WebGPU call out of the program costs a crossing, a
// look-up and its 64-bit numbers as BigInts: of a phone's 0.24 ms a submit (S22, 2026-12-26) more than half was that, not the browser's
// own work. The calls themselves, their order and the submits are the same. What is rare (images copied, blits, clears) still goes through
// webgpu.h: vkw_encoder gives it the encoder the page's side has open.
// The way before, to compare (oldWays): VKWGPU_OLD=stream.news.clock in the address, any of them or `all`; under way with vkw_old (gpu old <..>).
#pragma once
#include <emscripten/em_js.h>
#include <bit>
#include <cmath>
#include <vector>
namespace vkw
{
enum SOp : uint32_t
{
    S_Compute, S_End, S_Pipe, S_Group, S_GroupAt, S_Dispatch, S_DispatchInd, S_Render, S_Viewport, S_Scissor, S_Stencil, S_Vertex, S_Index,
    S_Draw, S_DrawIndexed, S_DrawInd, S_CopyB, S_ClearB, S_Stamp, S_Finish, S_Write, S_Submit, S_Open
};
enum Old : uint32_t { kOldStream = 1, kOldNews = 2, kOldClock = 4 };   // each call by itself; main() told of each submit; the system's clock
static uint32_t oldNames(const char *s)
{
    const auto has = [&](const char *n) { return s && (strstr(s, n) || strstr(s, "all")); };
    return (has("stream") ? kOldStream : 0u) | (has("news") ? kOldNews : 0u) | (has("clock") ? kOldClock : 0u);
}
static uint32_t &oldWays() { static uint32_t o = oldNames(getenv("VKWGPU_OLD")); return o; }
// done: rows of {submit, ms, when main() last went to sleep, when it last woke} (flight.h reads them later), and how many were written.
EM_JS(void, vkw_stream_init, (WGPUDevice d, WGPUQueue q, double *rows, uint32_t *count, uint32_t cap, double *slept, double *woke, int names), {
    const T = WebGPU.Internals.jsObjects, S = Module.vkwS = { d: T[d >>> 0], q: T[q >>> 0], enc: null, p: null, list: [], want: Infinity, at: 1, news: true };
    // at: the number of the submit whose commands are being recorded; a traced page's encoders carry it, so the browser's own messages do
    S.make = () => S.d.createCommandEncoder(names ? { label: 'submit #' + S.at } : undefined);
    S.done = id => {
        const n = HEAPU32[count >>> 2], r = (rows >>> 3) + 4 * (n % cap);
        HEAPF64[r] = id, HEAPF64[r + 1] = performance.timeOrigin + performance.now(), HEAPF64[r + 2] = HEAPF64[slept >>> 3], HEAPF64[r + 3] = HEAPF64[woke >>> 3];
        HEAPU32[count >>> 2] = n + 1;
        if (id >= S.want && Module.vkwWake) Module.vkwWake();
    };
    S.track = id => { const f = () => S.news ? S.done(id) : Module._vkw_told(id); S.q.onSubmittedWorkDone().then(f, f); };
});
EM_JS_DEPS(vkw_stream, "$WebGPU");
EM_JS(void, vkw_track, (uint32_t id), { const S = Module.vkwS; S.track(id), S.at = id + 1; });
EM_JS(void, vkw_news, (int on), { Module.vkwS.news = !!on; });
EM_JS(void, vkw_lose, (), { Module.vkwS.d.destroy(); });      // (a test: vkw_stand)
EM_JS(void, vkw_want, (double id), { Module.vkwS.want = id < 0 ? Infinity : id; });    // main() sleeps until this one is done
EM_JS(WGPUCommandEncoder, vkw_encoder, (), { const S = Module.vkwS; return WebGPU.importJsCommandEncoder(S.enc ||= S.make()); });
EM_JS(void, vkw_play, (const uint32_t *ops, uint32_t n), {
    const T = WebGPU.Internals.jsObjects, S = Module.vkwS, U = HEAPU32, F = HEAPF32;
    const enc = () => S.enc ||= S.make();
    let i = ops >>> 2, p = S.p, op = 0;
    const end = i + n;
    try {
        while (i < end) switch (op = U[i++]) {
        case 0: p = enc().beginComputePass(); break;
        case 1: p.end(), p = null; break;
        case 2: p.setPipeline(T[U[i++]]); break;
        case 3: p.setBindGroup(U[i], T[U[i + 1]]), i += 2; break;
        case 4: p.setBindGroup(U[i], T[U[i + 1]], U, i + 2, 2), i += 4; break;
        case 5: p.dispatchWorkgroups(U[i], U[i + 1], U[i + 2]), i += 3; break;
        case 6: p.dispatchWorkgroupsIndirect(T[U[i]], U[i + 1]), i += 2; break;
        case 7: {
            const d = { colorAttachments: [] };
            let k = U[i++];
            const ds = U[i++];
            for (; k; --k, i += 10)
                d.colorAttachments.push(U[i] ? { view: T[U[i]], resolveTarget: T[U[i + 1]], depthSlice: U[i + 2] === 0xFFFFFFFF ? undefined : U[i + 2], loadOp: U[i + 3] === 1 ? 'load' : 'clear',
                    storeOp: U[i + 4] === 1 ? 'store' : 'discard', clearValue: U[i + 5] ? [U[i + 6], U[i + 7], U[i + 8], U[i + 9]] : [F[i + 6], F[i + 7], F[i + 8], F[i + 9]] } : undefined);
            if (ds) {
                const L = [undefined, 'load', 'clear'], O = [undefined, 'store', 'discard'];
                d.depthStencilAttachment = { view: T[U[i]], depthClearValue: F[i + 1], depthLoadOp: L[U[i + 2]], depthStoreOp: O[U[i + 3]], depthReadOnly: !!U[i + 4],
                    stencilClearValue: U[i + 5], stencilLoadOp: L[U[i + 6]], stencilStoreOp: O[U[i + 7]], stencilReadOnly: !!U[i + 8] };
                i += 9;
            }
            p = enc().beginRenderPass(d);
            break;
        }
        case 8: p.setViewport(F[i], F[i + 1], F[i + 2], F[i + 3], F[i + 4], F[i + 5]), i += 6; break;
        case 9: p.setScissorRect(U[i], U[i + 1], U[i + 2], U[i + 3]), i += 4; break;
        case 10: p.setStencilReference(U[i++]); break;
        case 11: p.setVertexBuffer(U[i], T[U[i + 1]], U[i + 2], U[i + 3]), i += 4; break;
        case 12: p.setIndexBuffer(T[U[i]], U[i + 1] === 1 ? 'uint16' : 'uint32', U[i + 2], U[i + 3]), i += 4; break;
        case 13: p.draw(U[i], U[i + 1], U[i + 2], U[i + 3]), i += 4; break;
        case 14: p.drawIndexed(U[i], U[i + 1], U[i + 2], U[i + 3] | 0, U[i + 4]), i += 5; break;
        case 15: p.drawIndirect(T[U[i]], U[i + 1]), i += 2; break;
        case 16: enc().copyBufferToBuffer(T[U[i]], U[i + 1], T[U[i + 2]], U[i + 3], U[i + 4]), i += 5; break;
        case 17: enc().clearBuffer(T[U[i]], U[i + 1], U[i + 2]), i += 3; break;
        case 18: p.writeTimestamp(T[U[i]], U[i + 1]), i += 2; break;
        case 19: S.list.push(enc().finish(), U[i], U[i + 1]), S.enc = null, S.at = U[i] + 1, i += 2; break;
        case 20: S.q.writeBuffer(T[U[i]], U[i + 1], HEAPU8.subarray(U[i + 2], U[i + 2] + U[i + 3]), 0, U[i + 3]), i += 4; break;
        case 21: { const l = S.list; S.list = []; const at = S.at; for (let k = 0; k < l.length; k += 3) { S.at = l[k + 1]; S.q.submit([l[k]]); if (l[k + 2]) S.track(S.at); } S.at = at; break; }
        case 22: enc(); break;
        default: throw new Error('no such command');
        }
    } catch (e) { console.error(`vkw_play: submit #${S.at}, command ${op} at ${i - (ops >>> 2)} of ${n}: ${e && e.stack || e}`); Module._vkw_flight_say?.(S.at); throw e; }
    S.p = p;
});
static std::vector<uint32_t> g_ops;
// The same commands through webgpu.h, a call for each (kOldStream)
struct Direct { WGPUCommandEncoder enc; WGPUComputePassEncoder cp; WGPURenderPassEncoder rp; struct Held { WGPUCommandBuffer c; uint32_t id, tell; }; std::vector<Held> held; };
static Direct g_direct;
static void toldBy(uint32_t id);
static void playDirect(const uint32_t *u, uint32_t n)
{
    Direct &d = g_direct;
    const auto enc = [&] { return d.enc ? d.enc : d.enc = wgpuDeviceCreateCommandEncoder(dev(), nullptr); };
    const auto F = [](uint32_t v) { return std::bit_cast<float>(v); };
    const auto P = [](uint32_t v) { return (uintptr_t)v; };
    for (const uint32_t *end = u + n; u < end;)
        switch (*u++)
        {
        case S_Compute: d.cp = wgpuCommandEncoderBeginComputePass(enc(), nullptr); break;
        case S_End:
            if (d.cp) wgpuComputePassEncoderEnd(d.cp), wgpuComputePassEncoderRelease(d.cp), d.cp = nullptr;
            else wgpuRenderPassEncoderEnd(d.rp), wgpuRenderPassEncoderRelease(d.rp), d.rp = nullptr;
            break;
        case S_Pipe: d.cp ? wgpuComputePassEncoderSetPipeline(d.cp, (WGPUComputePipeline)P(*u)) : wgpuRenderPassEncoderSetPipeline(d.rp, (WGPURenderPipeline)P(*u)), ++u; break;
        case S_Group: case S_GroupAt:
        {
            const uint32_t k = u[-1] == S_GroupAt ? 2 : 0;
            d.cp ? wgpuComputePassEncoderSetBindGroup(d.cp, u[0], (WGPUBindGroup)P(u[1]), k, k ? u + 2 : nullptr) : wgpuRenderPassEncoderSetBindGroup(d.rp, u[0], (WGPUBindGroup)P(u[1]), k, k ? u + 2 : nullptr);
            u += 2 + k;
            break;
        }
        case S_Dispatch: wgpuComputePassEncoderDispatchWorkgroups(d.cp, u[0], u[1], u[2]), u += 3; break;
        case S_DispatchInd: wgpuComputePassEncoderDispatchWorkgroupsIndirect(d.cp, (WGPUBuffer)P(u[0]), u[1]), u += 2; break;
        case S_Render:
        {
            const uint32_t k = *u++, z = *u++;
            WGPURenderPassColorAttachment c[8];
            for (uint32_t i = 0; i < k; ++i, u += 10)
            {
                c[i] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
                c[i].view = (WGPUTextureView)P(u[0]), c[i].resolveTarget = (WGPUTextureView)P(u[1]), c[i].depthSlice = u[2], c[i].loadOp = (WGPULoadOp)u[3], c[i].storeOp = (WGPUStoreOp)u[4];
                const auto v = [&](int at) { return u[5] ? (double)u[at] : (double)F(u[at]); };
                c[i].clearValue = {v(6), v(7), v(8), v(9)};
            }
            WGPURenderPassDepthStencilAttachment s = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            WGPURenderPassDescriptor r{};
            r.colorAttachmentCount = k, r.colorAttachments = c;
            if (z)
            {
                s.view = (WGPUTextureView)P(u[0]), s.depthClearValue = F(u[1]), s.depthLoadOp = (WGPULoadOp)u[2], s.depthStoreOp = (WGPUStoreOp)u[3], s.depthReadOnly = u[4];
                s.stencilClearValue = u[5], s.stencilLoadOp = (WGPULoadOp)u[6], s.stencilStoreOp = (WGPUStoreOp)u[7], s.stencilReadOnly = u[8];
                u += 9, r.depthStencilAttachment = &s;
            }
            d.rp = wgpuCommandEncoderBeginRenderPass(enc(), &r);
            break;
        }
        case S_Viewport: wgpuRenderPassEncoderSetViewport(d.rp, F(u[0]), F(u[1]), F(u[2]), F(u[3]), F(u[4]), F(u[5])), u += 6; break;
        case S_Scissor: wgpuRenderPassEncoderSetScissorRect(d.rp, u[0], u[1], u[2], u[3]), u += 4; break;
        case S_Stencil: wgpuRenderPassEncoderSetStencilReference(d.rp, *u++); break;
        case S_Vertex: wgpuRenderPassEncoderSetVertexBuffer(d.rp, u[0], (WGPUBuffer)P(u[1]), u[2], u[3]), u += 4; break;
        case S_Index: wgpuRenderPassEncoderSetIndexBuffer(d.rp, (WGPUBuffer)P(u[0]), (WGPUIndexFormat)u[1], u[2], u[3]), u += 4; break;
        case S_Draw: wgpuRenderPassEncoderDraw(d.rp, u[0], u[1], u[2], u[3]), u += 4; break;
        case S_DrawIndexed: wgpuRenderPassEncoderDrawIndexed(d.rp, u[0], u[1], u[2], (int32_t)u[3], u[4]), u += 5; break;
        case S_DrawInd: wgpuRenderPassEncoderDrawIndirect(d.rp, (WGPUBuffer)P(u[0]), u[1]), u += 2; break;
        case S_CopyB: wgpuCommandEncoderCopyBufferToBuffer(enc(), (WGPUBuffer)P(u[0]), u[1], (WGPUBuffer)P(u[2]), u[3], u[4]), u += 5; break;
        case S_ClearB: wgpuCommandEncoderClearBuffer(enc(), (WGPUBuffer)P(u[0]), u[1], u[2]), u += 3; break;
        case S_Stamp: d.cp ? wgpuComputePassEncoderWriteTimestamp(d.cp, (WGPUQuerySet)P(u[0]), u[1]) : wgpuRenderPassEncoderWriteTimestamp(d.rp, (WGPUQuerySet)P(u[0]), u[1]), u += 2; break;
        case S_Finish:
            d.held.push_back({wgpuCommandEncoderFinish(enc(), nullptr), u[0], u[1]}), u += 2;
            wgpuCommandEncoderRelease(d.enc), d.enc = nullptr;
            break;
        case S_Write: wgpuQueueWriteBuffer(queue(), (WGPUBuffer)P(u[0]), u[1], (const void *)P(u[2]), u[3]), u += 4; break;
        case S_Submit:
            for (const auto &h : d.held)
            {
                wgpuQueueSubmit(queue(), 1, &h.c);
                if (h.tell) toldBy(h.id);
                wgpuCommandBufferRelease(h.c);
            }
            d.held.clear();
            break;
        case S_Open: enc(); break;
        default: logf(2, "playDirect: no command %u", u[-1]); return;
        }
}
static uint32_t word(const void *p) { return (uint32_t)(uintptr_t)p; }
static uint32_t word(uint64_t v) { return (uint32_t)v; }
static uint32_t word(uint32_t v) { return v; }
static uint32_t word(int v) { return (uint32_t)v; }
static uint32_t word(float v) { return std::bit_cast<uint32_t>(v); }
static void play();
template <class... A> static void put(SOp op, A... a)
{
    const size_t at = g_ops.size();
    g_ops.resize(at + 1 + sizeof...(a));
    uint32_t *o = g_ops.data() + at;
    *o++ = op;
    ((*o++ = word(a)), ...);
    if (oldWays() & kOldStream) play();
}
static double g_playMs;       // since the last vkw_report: in the browser's calls (measured only in a traced page)
static uint32_t g_plays;
static void play()
{
    if (g_ops.empty()) return;
    static const bool timed = vkw_trace() != 0;
    const double t0 = timed ? emscripten_get_now() : 0;
    oldWays() & kOldStream ? playDirect(g_ops.data(), (uint32_t)g_ops.size()) : vkw_play(g_ops.data(), (uint32_t)g_ops.size());
    g_ops.clear();
    if (timed) g_playMs += emscripten_get_now() - t0, ++g_plays;
}
// For webgpu.h: the encoder that is open, with a hold of its own
static WGPUCommandEncoder openEncoder()
{
    if (!(oldWays() & kOldStream)) return vkw_encoder();
    put(S_Open), wgpuCommandEncoderAddRef(g_direct.enc);
    return g_direct.enc;
}
} // namespace vkw
