#!/usr/bin/env python3
"""Attributes Metal render-encoder GPU time to guest shaders (ordinal method).

MoltenVK does not surface Vulkan debug labels as Metal encoder labels, so
xenia instead logs the ordered per-frame sequence of render-pass begins
(VulkanShaderPassOrder lines, emitted with --vulkan_gpu_shader_labels=true).
The kth vkCmdBeginRenderPass RenderEncoder of a traced GPU frame corresponds
to the kth entry of that frame's sequence, so render-encoder durations from
the Metal System Trace encoders-list table can be summed per shader pair.
The presenter's gamma render pass is not part of the logged sequence, so a
frame aligns when its encoder count is len(order) (+0..2 extra).

Usage:
  xenia_gpu_shader_attribution.py TRACE.trace XENIA.log

The encoders-list XML is exported next to the trace (reused if present).
"""
import os
import re
import subprocess
import sys

ROW_RE = re.compile(r"<row>.*?</row>", re.S)
ID_VALUE_RE = re.compile(r'<([\w-]+)\s+id="(\d+)"(?:[^>]*?)>([^<]*)<')
LABEL_RE = re.compile(r'<metal-object-label\s+(?:id|ref)="(\d+)"[^>]*>([^<]*)<')


def export_encoders_list(trace_path, xml_path):
    if os.path.exists(xml_path):
        return
    cmd = [
        "xcrun", "xctrace", "export", "--input", trace_path,
        "--xpath",
        '/trace-toc/run[@number="1"]/data/table'
        '[@schema="metal-application-encoders-list"]',
        "--output", xml_path,
    ]
    print("Exporting encoders list (can take ~30 s for large traces)...")
    subprocess.run(cmd, check=True)


def parse_encoders(xml_path):
    """{frame_number: [duration_ns of each BeginRenderPass encoder]}."""
    id_values = {}
    frames = {}
    with open(xml_path, encoding="utf-8", errors="replace") as f:
        data = f.read()
    for row_m in ROW_RE.finditer(data):
        row = row_m.group(0)
        for tag, id_str, value in ID_VALUE_RE.findall(row):
            id_values[int(id_str)] = value

        def field(name):
            m = re.search(r'<%s\s+id="\d+"[^>]*>([^<]*)<' % name, row)
            if m:
                return m.group(1)
            m = re.search(r'<%s\s+ref="(\d+)"\s*/>' % name, row)
            if m:
                return id_values.get(int(m.group(1)), "")
            return ""

        duration_text = field("duration")
        frame_text = field("gpu-frame-number")
        if not duration_text or not frame_text:
            continue
        fm = re.search(r"(\d+)", frame_text)
        if not fm:
            continue
        labels = [id_values.get(int(i), c) for i, c in LABEL_RE.findall(row)]
        # Columns: cmdbuffer, cmdbuffer-indexed, encoder, encoder-indexed.
        encoder_label = labels[2] if len(labels) >= 4 else (
            labels[-1] if labels else "")
        if "BeginRenderPass" in encoder_label:
            frames.setdefault(int(fm.group(1)), []).append(int(duration_text))
    return frames


def parse_pass_order(log_path):
    """Ordered per-frame [(vertex_hash, pixel_hash)]; (0, 0) = non-draw."""
    arrays = []
    line_re = re.compile(r"VulkanShaderPassOrder count=(\d+) entries=(\S*)")
    pair_re = re.compile(r"([0-9A-Fa-f]{16}):([0-9A-Fa-f]{16})")
    with open(log_path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = line_re.search(line)
            if not m:
                continue
            entries = []
            for token in m.group(2).split(","):
                pm = pair_re.fullmatch(token)
                if pm:
                    entries.append((int(pm.group(1), 16),
                                    int(pm.group(2), 16)))
                elif token == "c":
                    entries.append((0, 0))
            arrays.append(entries)
    return arrays


def find_session_offset(order_arrays, trace_counts, window=10):
    """Finds the log-array index where the traced window starts.

    The log covers the entire session while the trace covers only its last
    seconds, so the first traced frame corresponds to some unknown offset.
    Slides over the log comparing per-frame pass counts (tolerating the
    presenter's +0..2 extra encoders) and returns the offset with the most
    matches over the window.
    """
    window = min(window, len(trace_counts))
    best_off, best_ok = None, -1
    last = len(order_arrays) - window
    for off in range(0, max(last, 0) + 1):
        ok = 0
        for k in range(window):
            length = len(order_arrays[off + k])
            count = trace_counts[k]
            if length == count or length == count - 1 or length == count - 2:
                ok += 1
        if ok > best_ok:
            best_ok = ok
            best_off = off
            if ok == window:
                break
    return best_off, best_ok


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    trace_path, log_path = sys.argv[1], sys.argv[2]
    xml_path = os.path.splitext(trace_path)[0] + "_encoders.xml"
    export_encoders_list(trace_path, xml_path)

    print("Parsing encoders...")
    frames = parse_encoders(xml_path)
    print("Parsing pass order from %s..." % log_path)
    order_arrays = parse_pass_order(log_path)
    print("%d traced frames with render encoders, %d logged pass-order "
          "frames" % (len(frames), len(order_arrays)))

    totals = {}
    sentinel_time = 0
    sentinel_count = 0
    attributed_encoders = 0
    extra_encoders = 0
    aligned_frames = 0
    unaligned_frames = 0
    sorted_frames = sorted(frames.items())
    trace_counts = [len(d) for _, d in sorted_frames]
    offset, offset_ok = find_session_offset(order_arrays, trace_counts)
    if offset is None or offset_ok <= 0:
        print("ERROR: could not locate the traced window in the log "
              "(no count signature match). Was the log written with "
              "--vulkan_gpu_shader_labels=true for this session?")
        return 1
    print("Traced window starts at log frame %d (signature %d/%d)" %
          (offset, offset_ok, min(10, len(trace_counts))))
    order_index = offset
    for number in sorted_frames:
        durations = number[1]
        frame_number = number[0]
        matched = None
        # The presenter's gamma render pass adds BeginRenderPass encoders
        # beyond the logged RT-cache sequence (HUD passes use other labels).
        j = order_index
        while j < min(len(order_arrays), order_index + 4):
            length = len(order_arrays[j])
            if length in (len(durations), len(durations) - 1,
                          len(durations) - 2):
                matched = j
                break
            j += 1
        if matched is None:
            unaligned_frames += 1
            continue
        entries = order_arrays[matched]
        order_index = matched + 1
        aligned_frames += 1
        for k, dur in enumerate(durations):
            if k < len(entries):
                vs, ps = entries[k]
                t = totals.setdefault((vs, ps), [0, 0])
                t[0] += dur
                t[1] += 1
                if vs == 0 and ps == 0:
                    sentinel_time += dur
                    sentinel_count += 1
                attributed_encoders += 1
            else:
                extra_encoders += 1

    total_ns = sum(t[0] for t in totals.values())
    print("")
    print("Aligned frames: %d, unaligned: %d" %
          (aligned_frames, unaligned_frames))
    print("Attributed render encoders: %d; extra present/HUD: %d" %
          (attributed_encoders, extra_encoders))
    print("Attributed render GPU time: %.2f ms" % (total_ns / 1e6,))
    if sentinel_count:
        print("Non-draw (clear/transfer) passes: %d, %.2f ms" %
              (sentinel_count, sentinel_time / 1e6))
    ranked = sorted(totals.items(), key=lambda kv: -kv[1][0])
    print("")
    print("Top shader pairs by total render-encoder GPU time:")
    print("%-40s %10s %8s %8s %8s" %
          ("shaders", "time ms", "share", "count", "avg us"))
    draw_total_ns = total_ns - sentinel_time
    for (vs, ps), (time_ns, count) in ranked[:30]:
        name = ("vs_%016X ps_%016X" % (vs, ps)) if vs else \
               "(clear/transfer)"
        share = time_ns / draw_total_ns * 100 if draw_total_ns else 0.0
        print("%-40s %10.2f %7.2f%% %8d %8.2f" %
              (name, time_ns / 1e6, share, count, time_ns / count / 1e3))
    return 0


if __name__ == "__main__":
    sys.exit(main())
