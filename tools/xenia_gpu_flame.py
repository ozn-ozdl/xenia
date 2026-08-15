#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Render an interactive HTML flame graph of GPU encoder work from a
Metal System Trace recorded by tools/xenia_gpu_trace.sh.

The trace is exported via `xctrace export` (table
metal-application-encoders-list) and rendered into a self-contained HTML
file with:

  * overall per-encoder-type totals (render / compute / blit / other),
  * one stacked bar per frame showing each frame's encoder-type share
    (the main "what is limiting each frame" view),
  * a per-frame encoder timeline (Gantt / flame view) you can zoom into,
  * a top-N largest individual encoders table.

Note on clock domain: the per-encoder "start + duration" comes from the
Metal System Trace's encoder list. Cross-check it against MTL_HUD for the
same run (CB GPU) or, better, compare the per-frame encoder totals against
the HUD's per-encoder-type GPU averages to confirm whether the trace
intervals are true GPU-execution times on the device in question.

Usage:
  tools/xenia_gpu_flame.py CAPTURE.trace [OUTPUT.html]

  Defaults OUTPUT.html to CAPTURE.trace with the extension replaced by .html
  in the same directory.

Requirements:
  xctrace (Xcode / Command Line Tools).
"""

import json
import os
import re
import subprocess
import sys

XCTRACE = "/usr/bin/xctrace"

ROW_START_RE = re.compile(r"<row>", re.I)
ROW_END = "</row>"
START_RE = re.compile(r"<start-time[^>]*>(\d+)</start-time>")
DUR_RE = re.compile(r"<duration[^>]*>(\d+)</duration>")
FRAME_RE = re.compile(r"<gpu-frame-number[^>]*>(\d+)</gpu-frame-number>")
# metal-object-label appears multiple times: cmdbuffer-label,
# cmdbuffer-label-indexed, encoder-label, encoder-label-indexed.
LABEL_RE = re.compile(r"<metal-object-label[^>]*>([^<]*)</metal-object-label>")
CB_ID_RE = re.compile(r"<metal-command-buffer-id[^>]*>(\d+)</metal-command-buffer-id>")
EVENT_RE = re.compile(r"<metal-event-name[^>]*>([^<]*)</metal-event-name>")

TYPE_RENDER = 0
TYPE_COMPUTE = 1
TYPE_BLIT = 2
TYPE_OTHER = 3
TYPE_NAMES = ["render", "compute", "blit", "other"]
TYPE_COLORS = ["#4a90d9", "#52b052", "#e0653f", "#9a9aa0"]


def encoder_type(label: str) -> int:
    l = label.lower()
    if "renderencoder" in l or "renderpass" in l or "render encoder" in l:
        return TYPE_RENDER
    if "computeencoder" in l or "compute encoder" in l or "dispatch" in l:
        return TYPE_COMPUTE
    if ("blitencoder" in l or "blit encoder" in l or "blit command" in l
            or "copybuffer" in l or "present" in l or "copy" in l):
        return TYPE_BLIT
    return TYPE_OTHER


def parse_rows_export(export_file):
    """Yield dicts for each <row> in the export XML file.

    The xctrace export reuses elements by id: the first occurrence carries the
    text (id="N"), later occurrences are self-closing refs (ref="N"). This
    resolves both, so labels are never lost.
    """
    data = open(export_file, "r", errors="replace").read()
    # Collect id -> text for every element type (single pass each).
    defs = {}
    for pat in (START_DEF_RE_TXT, DUR_DEF_RE_TXT, LABEL_DEF_RE_TXT,
                EVENT_DEF_RE_TXT, FRAME_DEF_RE_TXT):
        m = {}
        for g in pat.finditer(data):
            m[g.group(1)] = g.group(2)
        defs[pat] = m
    label_def = defs[LABEL_DEF_RE_TXT]
    event_def = defs[EVENT_DEF_RE_TXT]
    frame_def = defs[FRAME_DEF_RE_TXT]
    start_def = defs[START_DEF_RE_TXT]
    dur_def = defs[DUR_DEF_RE_TXT]

    def resolve(el_re, row, fallback_map, fallback_attr):
        """Resolve the value of an element that may be a def or a ref."""
        m = el_re.search(row)
        if not m:
            return None
        if m.group("ref"):
            return fallback_map.get(m.group("ref"))
        return fallback_map.get(m.group("id"), m.group("text"))

    for m_row in ROW_RE.finditer(data):
        row = m_row.group(1)
        m_start = resolve(START_EL_RE, row, start_def, None)
        m_dur = resolve(DUR_EL_RE, row, dur_def, None)
        if m_start is None or m_dur is None:
            continue
        m_fel = FRAME_EL_RE.search(row)
        frame = None
        if m_fel:
            if m_fel.group("ref"):
                frame = frame_def.get(m_fel.group("ref"))
            else:
                frame = frame_def.get(m_fel.group("id"), m_fel.group("text"))
        # Label elements in order: cmdbuffer-label, cmdbuffer-indexed,
        # encoder-label, encoder-indexed. Each is a def or a ref.
        labels = []
        for el in LABEL_EL_RE.finditer(row):
            if el.group("ref"):
                labels.append(label_def.get(el.group("ref"), ""))
            else:
                labels.append(el.group("text") or "")
        m_ev = EVENT_EL_RE.search(row)
        event = ""
        if m_ev and m_ev.group("ref"):
            event = event_def.get(m_ev.group("ref"), "")
        elif m_ev:
            event = event_def.get(m_ev.group("id"), m_ev.group("text"))
        yield {
            "start": int(m_start),
            "dur": int(m_dur),
            "frame": frame,
            "cb": labels[0] if labels else "",
            "cb_idx": labels[1] if len(labels) > 1 else "",
            "encoder": labels[2] if len(labels) > 2 else
                       (labels[0] if labels else ""),
            "encoder_idx": labels[3] if len(labels) > 3 else "",
            "event": event,
        }


ROW_RE = re.compile(r"<row>(.*?)</row>", re.S)
# Defs (first occurrence, carries text), text-level.
START_DEF_RE_TXT = re.compile(
    r'<start-time id="(\d+)"[^>]*>([^<]*)</start-time>')
DUR_DEF_RE_TXT = re.compile(
    r'<duration id="(\d+)"[^>]*>([^<]*)</duration>')
LABEL_DEF_RE_TXT = re.compile(
    r'<metal-object-label id="(\d+)"[^>]*>([^<]*)</metal-object-label>')
EVENT_DEF_RE_TXT = re.compile(
    r'<metal-event-name id="(\d+)"[^>]*>([^<]*)</metal-event-name>')
FRAME_DEF_RE_TXT = re.compile(
    r'<gpu-frame-number id="(\d+)"[^>]*>([^<]*)</gpu-frame-number>')
# Row-level element matchers (def or ref).
START_EL_RE = re.compile(
    r'<start-time(?:(?: id="(?P<id>\d+)"[^>]*>)(?P<text>[^<]*)</start-time>| ref="(?P<ref>\d+)"[^>]*/>)')
DUR_EL_RE = re.compile(
    r'<duration(?:(?: id="(?P<id>\d+)"[^>]*>)(?P<text>[^<]*)</duration>| ref="(?P<ref>\d+)"[^>]*/>)')
# Row-level element matcher: def or self-closing ref, in document order.
LABEL_EL_RE = re.compile(
    r'<metal-object-label(?:(?: id="(?P<id>\d+)"[^>]*>)(?P<text>[^<]*)</metal-object-label>| ref="(?P<ref>\d+)"[^>]*/>)')
FRAME_EL_RE = re.compile(
    r'<gpu-frame-number(?:(?: id="(?P<id>\d+)"[^>]*>)(?P<text>[^<]*)</gpu-frame-number>| ref="(?P<ref>\d+)"[^>]*/>)')
EVENT_EL_RE = re.compile(
    r'<metal-event-name(?:(?: id="(?P<id>\d+)"[^>]*>)(?P<text>[^<]*)</metal-event-name>| ref="(?P<ref>\d+)"[^>]*/>)')


def ns2ms(ns: float) -> float:
    return ns / 1e6


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1
    trace = argv[1]
    out_html = argv[2] if len(argv) > 2 else None
    if out_html is None:
        out_html = os.path.splitext(trace)[0] + ".html"
    if not (os.path.isfile(trace) or os.path.isdir(trace)):
        print(f"Trace not found: {trace}", file=sys.stderr)
        return 1

    # Meta info (process/device) from the TOC.
    meta = {}
    try:
        toc = subprocess.run(
            [XCTRACE, "export", "--input", trace, "--toc"],
            capture_output=True, text=True).stdout
        m = re.search(r'<process[^>]*name="([^"]*)"[^>]*pid="(\d+)"', toc)
        if m:
            meta["process"] = f"{m.group(1)} (pid {m.group(2)})"
        m = re.search(r'model="([^"]*)"', toc)
        if m:
            meta["device"] = m.group(1)
        m = re.search(r'<duration>([\d.]+)([smdh]? )?', toc)
        if m:
            meta["trace_duration"] = m.group(1)
    except OSError as e:
        print(f"xctrace not available: {e}", file=sys.stderr)
        return 1

    print(f"Exporting encoder data from {trace} ...")
    export_cmd = [
        XCTRACE, "export", "--input", trace,
        "--xpath", "/trace-toc/run[@number=\"1\"]"
                   "/data/table[@schema=\"metal-application-encoders-list\"]",
    ]
    import tempfile
    export_file = tempfile.NamedTemporaryFile(
        prefix="xenia_flame_export_", suffix=".xml", delete=False).name
    try:
        with open(export_file, "wb") as f:
            proc = subprocess.run(export_cmd, stdout=f, stderr=subprocess.DEVNULL)
    except OSError as e:
        print(f"export failed: {e}", file=sys.stderr)
        return 1

    frames = {}  # frame -> dict(start,end counts,type_totals)
    frame_encoders = {}  # frame -> [enc]
    all_encoders = []  # every encoder (for top-N)
    total_type = [0, 0, 0, 0]
    total_count = [0, 0, 0, 0]
    min_start = None
    max_end = None
    n_parsed = 0
    for enc in parse_rows_export(export_file):
        n_parsed += 1
        t = encoder_type(enc["encoder"])
        total_type[t] += enc["dur"]
        total_count[t] += 1
        if min_start is None or enc["start"] < min_start:
            min_start = enc["start"]
        e = enc["start"] + enc["dur"]
        if max_end is None or e > max_end:
            max_end = e
        fr = enc["frame"]
        if fr is not None:
            frd = frames.setdefault(fr, {
                "start": enc["start"], "end": e,
                "totals": [0, 0, 0, 0], "count": 0})
            if enc["start"] < frd["start"]:
                frd["start"] = enc["start"]
            if e > frd["end"]:
                frd["end"] = e
            frd["totals"][t] += enc["dur"]
            frd["count"] += 1
            frame_encoders.setdefault(fr, []).append(enc)
        all_encoders.append(enc)
    os.unlink(export_file)
    if n_parsed == 0:
        print("No encoder entries found in the trace (is it a Metal System "
              "Trace of a process that recorded Metal encoders?).",
              file=sys.stderr)
        return 1
    print(f"Parsed {n_parsed} encoder entries across "
          f"{len(frames)} frames.")

    # Which frames get full per-encoder detail embedded.
    frame_list = sorted(frames.keys())
    heavy = sorted(frame_list, key=lambda f: frames[f]["end"] -
                    frames[f]["start"], reverse=True)[:60]
    heavy_set = set(heavy)
    step = max(1, len(frame_list) // 60)
    sampled = [f for f in frame_list[::step]]
    detailed = set(list(heavy[:5]) + list(heavy) + list(sampled))
    # first 6 and last 6 frames
    detailed |= set(frame_list[:6])
    detailed |= set(frame_list[-6:])
    detailed = {f for f in frame_list if f in detailed}

    # Label interning for embedded detail.
    label_pool = []
    label_to_id = {}
    def intern_label(l):
        if l not in label_to_id:
            label_to_id[l] = len(label_pool)
            label_pool.append(l)
        return label_to_id[l]

    detail_data = {}
    max_frame_gpu = 0
    for f in frame_list:
        fd = frames[f]
        span = fd["end"] - fd["start"]
        if span > max_frame_gpu:
            max_frame_gpu = span
        encs = sorted(frame_encoders[f], key=lambda x: x["start"])
        frame_start = frames[f]["start"]
        detail_data[f] = {
            "span": frames[f]["end"] - frame_start,
            "encs": [[e["start"] - frame_start, e["dur"],
                      encoder_type(e["encoder"]),
                      intern_label(e["encoder"] if e["encoder"] else e["cb"]),
                      intern_label(e["cb"])]
                     for e in encs],
        }

    # Top encoders (all frames).
    top = sorted(all_encoders, key=lambda x: x["dur"], reverse=True)[:200]

    data = {
        "meta": {
            "process": meta.get("process", "?"),
            "device": meta.get("device", "?"),
            "trace_duration": meta.get("trace_duration", "?"),
            "encoders": n_parsed,
            "frames": len(frame_list),
            "first_frame": frame_list[0] if frame_list else None,
            "last_frame": frame_list[-1] if frame_list else None,
        },
        "typeNames": TYPE_NAMES,
        "typeColors": TYPE_COLORS,
        "totalType": total_type,
        "totalCount": total_count,
        "frameList": frame_list,
        "heaviest": heavy[:10],
        "maxFrameGpu": max_frame_gpu,
        "frames": {str(f): {
            "start": frames[f]["start"], "end": frames[f]["end"],
            "totals": frames[f]["totals"], "count": frames[f]["count"],
        } for f in frame_list},
        "detail": detail_data,
        "labels": label_pool,
        "top": [[e["encoder"], e["cb"], e["frame"], e["start"], e["dur"],
                 encoder_type(e["encoder"])] for e in top],
    }
    payload = json.dumps(data)

    html = RENDER_HTML.replace("/*__DATA__*/", payload)
    with open(out_html, "w") as f:
        f.write(html)
    print(f"Wrote {out_html}")
    print("Open it in a browser. Cross-check frame encoder totals vs MTL_HUD "
          "CB GPU for the same run.")
    return 0


RENDER_HTML = """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>GPU Work Flame Graph - xenia_canary</title>
<style>
body{font-family:-apple-system,Segoe UI,Helvetica,Arial,sans-serif;margin:20px;color:#ddd;background:#1e1e24;}
h1{font-size:18px;margin:0 0 4px;color:#fff;}
h2{font-size:14px;margin:22px 0 8px;color:#fff;border-bottom:1px solid #333;padding-bottom:4px;}
.meta{color:#9aa;font-size:12px;margin-bottom:8px;}
.bar{height:16px;border-radius:2px;display:inline-block;vertical-align:middle;}
.row{display:flex;align-items:center;margin:2px 0;font-size:11px;cursor:pointer;}
.row:hover{outline:1px solid #fff;}
.ridx{width:52px;color:#aab;flex:none;text-align:right;padding-right:8px;}
.rbar{width:520px;flex:none;height:16px;background:#2a2a32;border-radius:2px;overflow:hidden;}
.rlabel{font-family:ui-monospace,Menlo,monospace;margin-left:8px;color:#bcd;white-space:nowrap;}
.frame{display:flex;align-items:center;margin:2px 0;font-size:11px;cursor:pointer;}
.frame:hover{outline:1px solid #777;}
.fnum{width:56px;color:#aab;flex:none;text-align:right;padding-right:8px;font-family:ui-monospace,Menlo,monospace;}
.fbar{flex:none;height:12px;background:#2a2a32;border-radius:2px;overflow:hidden;position:relative;}
.fcount{font-family:ui-monospace,Menlo,monospace;margin-left:8px;color:#89a;width:120px;flex:none;}
.flabel{font-family:ui-monospace,Menlo,monospace;margin-left:8px;color:#bcd;}
#frames{max-height:340px;overflow-y:scroll;border:1px solid #333;padding:6px;background:#191920;}
#timeline{position:relative;width:100%;border:1px solid #444;overflow:auto;background:#15151a;}
.tlbox{position:absolute;border-radius:2px;overflow:hidden;font-size:10px;color:#fff;text-shadow:0 0 2px #000;line-height:13px;white-space:pre;box-sizing:border-box;}
.legend span{display:inline-block;margin-right:14px;font-size:12px;}
.legend .sw{width:12px;height:12px;border-radius:2px;display:inline-block;vertical-align:middle;margin-right:4px;}
table{border-collapse:collapse;font-size:11px;width:100%;}
th,td{border:1px solid #333;padding:3px 8px;text-align:right;font-family:ui-monospace,Menlo,monospace;}
th{background:#262630;color:#fff;text-align:left;}
tr:hover{background:#2a2a34;}
.sel{outline:2px solid #fff;}
select,button,input{background:#2a2a32;color:#ddd;border:1px solid #444;border-radius:3px;padding:3px 6px;margin:2px 4px 2px 0;font-size:12px;}
a{color:#7ab;}
.tooltip{position:fixed;pointer-events:none;background:#000c;color:#fff;padding:6px 8px;border-radius:4px;font-size:12px;font-family:ui-monospace,Menlo,monospace;border:1px solid #555;z-index:10;white-space:pre;max-width:640px;}
</style>
</head>
<body>
<h1>GPU Work Flame Graph &mdash; xenia_canary</h1>
<div class="meta" id="meta"></div>

<h2>Overall encoder-type totals</h2>
<div id="overall"></div>

<h2>Per-frame encoder-type breakdown &nbsp;<span style="font-weight:normal;font-size:11px;color:#89a">
click a frame to inspect; <button id="btnHemi">heaviest</button><button id="btnAll">all</button></span></h2>
<div id="frames"></div>

<h2>Selected frame encoder timeline
<select id="frameSel"></select>
<span style="font-weight:normal;font-size:11px;color:#89a">(only sampled + heaviest frames carry full detail)</span></h2>
<div id="timeline"><div style="padding:8px;color:#789">select a frame above or click a per-frame row</div></div>
<div id="tolabel"></div>

<h2>Longest individual encoders (all frames)</h2>
<table id="topTable"><thead><tr><th>#</th><th>Duration</th><th>Type</th><th>Frame</th><th>Encoder</th><th>Command Buffer</th></tr></thead><tbody></tbody></table>

<div class="tooltip" id="tip" style="display:none"></div>

<script>
const D = /*__DATA__*/;
const NS2MS = 1e-6;
const TNAMES = D.typeNames, TCOLORS = D.typeColors;
const fmt = ns => (ns*NS2MS).toFixed(2)+"ms";
const fmtLen = ns => (ns*NS2MS).toFixed(2).padStart(6)+"ms";

function el(tag, cls, html){const e=document.createElement(tag); if(cls)e.className=cls; if(html!==undefined)e.innerHTML=html; return e;}

document.getElementById('meta').textContent =
  "process: "+D.meta.process+" &mdash; device: "+D.meta.device+
  " &mdash; encoders: "+D.meta.encoders+" &mdash; frames: "+D.meta.frames+
  " ("+D.meta.first_frame+".."+D.meta.last_frame+") &mdash; trace: "+D.meta.trace_duration+"s";

// Legend
const legend=el('div','legend');
TNAMES.forEach((n,i)=>{legend.appendChild(el('span','',`<span class="sw" style="background:${TCOLORS[i]}"></span>${n}`));});
document.body.insertBefore(legend, document.getElementById('overall'));

// Overall totals
(function(){
  const t=D.totalType, c=D.totalCount;
  const sum=t.reduce((a,b)=>a+b,0);
  const over=document.getElementById('overall');
  const bar=el('div','','');
  bar.innerHTML=`<div class="row"><span class="ridx" style="text-align:left">all</span><span class="rbar"></span><span class="rlabel">${fmt(sum)} (${D.meta.encoders} events)</span></div>`;
  const inner=bar.querySelector('.rbar');
  t.forEach((ns,i)=>{
    if(ns<=0)return;
    const seg=document.createElement('div');
    seg.style.cssText=`display:inline-block;height:100%;background:${TCOLORS[i]};width:${(ns/sum*100).toFixed(2)}%;`;
    seg.title=`${TNAMES[i]}: ${fmt(ns)} (${(ns/sum*100).toFixed(1)}%), ${c[i]} encoders`;
    inner.appendChild(seg);
  });
  over.appendChild(bar);
})();

// Per-frame stacked rows
const framesEl=document.getElementById('frames');
const frameRows={};
function renderFrames(ids){
  framesEl.innerHTML='';
  ids.forEach(f=>{
    const fr=D.frames[String(f)];
    const span=fr.end-fr.start;
    const sum=fr.totals.reduce((a,b)=>a+b,0);
    const row=el('div','frame');
    row.appendChild(el('span','fnum','F'+f));
    const bar=el('span','fbar');
    bar.style.width=Math.max(2, D.maxFrameGpu? (span/D.maxFrameGpu*560):560)+'px';
    fr.totals.forEach((ns,i)=>{
      if(ns<=0)return;
      const seg=document.createElement('div');
      seg.style.cssText=`display:inline-block;height:100%;background:${TCOLORS[i]};width:${(ns/sum*100).toFixed(2)}%;`;
      seg.title=`${TNAMES[i]}: ${fmt(ns)}`;
      bar.appendChild(seg);
    });
    row.appendChild(bar);
    row.appendChild(el('span','fcount',`${fmt(span)} gpu · ${fr.count} enc`));
    row.appendChild(el('span','flabel',
      TNAMES.map((n,i)=>`${((fr.totals[i]/ (sum||1))*100).toFixed(0)}%${n[0]}`).join(' ')));
    row.onclick=()=>showFrame(f);
    framesEl.appendChild(row);
    frameRows[f]=row;
  });
}
renderFrames(D.frameList);
document.getElementById('btnAll').onclick=()=>renderFrames(D.frameList);
document.getElementById('btnHemi').onclick=()=>renderFrames(D.heaviest);

// Frame selector + timeline
const frameSel=document.getElementById('frameSel');
Object.keys(D.detail).sort((a,b)=>Number(a)-Number(b)).forEach(f=>{
  const o=document.createElement('option'); o.value=f; o.textContent='Frame '+f;
  frameSel.appendChild(o);
});
frameSel.onchange=()=>showFrame(Number(frameSel.value));
function showFrame(f){
  frameSel.value=String(f);
  Object.values(frameRows).forEach(r=>r.classList.remove('sel'));
  if(frameRows[f])frameRows[f].classList.add('sel');
  const tl=document.getElementById('timeline');
  if(!(f in D.detail)){
    tl.innerHTML=`<div style="padding:8px;color:#789">No per-encoder detail kept for Frame ${f} (sampling). Use the heaviest frames or pick a nearby detailed frame.</div>`;
    return;
  }
  const det=D.detail[f];
  const span=det.span, width=Math.max(900, span/D.maxFrameGpu*1400);
  // lane pack
  const items=det.encs.slice().sort((a,b)=>a[0]-b[0]);
  const laneEnd=[]; const lanes=[];
  items.forEach(e=>{
    let li=laneEnd.findIndex(le=>le<=e[0]);
    if(li<0){li=laneEnd.length; laneEnd.push(0);}
    laneEnd[li]=e[0]+e[1];
    lanes[li]=lanes[li]||[]; lanes[li].push(e);
  });
  const lh=22, h=2+lanes.length*lh;
  const tlc=document.createElement('div');
  tlc.style.width=width+'px'; tlc.style.height=h+'px'; tlc.style.position='relative';
  tl.innerHTML='';
  tl.appendChild(tlc);
  lanes.forEach((lane,li)=>{
    lane.forEach(e=>{
      const x=e[0]/span*width, w=e[1]/span*width;
      const box=el('div','tlbox');
      box.style.left=x+'px'; box.style.top=(2+li*lh)+'px';
      box.style.width=Math.max(1,w)+'px'; box.style.height=(lh-4)+'px';
      box.style.background=TCOLORS[e[2]];
      if(w>40) box.textContent=D.labels[e[3]];
      const tip=document.getElementById('tip');
      box.onmousemove=ev=>{tip.style.display='block';tip.style.left=(ev.clientX+12)+'px';tip.style.top=(ev.clientY+8)+'px';
        tip.textContent=`${D.labels[e[3]]}\ndur ${fmt(e[1])}  start ${fmt(e[0])}\n${TNAMES[e[2]]} · CB: ${D.labels[e[4]]}`;};
      box.onmouseleave=()=>tip.style.display='none';
      tlc.appendChild(box);
    });
  });
}
// show the heaviest frame by default
showFrame(D.heaviest[0]||D.frameList[0]);

// Top encoders
(function(){
  const tb=document.querySelector('#topTable tbody');
  D.top.forEach((r,i)=>{
    const tr=el('tr','');
    [String(i+1), fmtLen(r[4]), TNAMES[r[5]], 'F'+r[3],
     `<td style="text-align:left">${escapeHtml(r[0])}</td>`,
     `<td style="text-align:left">${escapeHtml(r[1])}</td>`].forEach(c=>{
      if(c.startsWith('<')||c.startsWith(' `')){tr.insertAdjacentHTML('beforeend',c);}
      else tr.appendChild(el(i?'td':'th','',c));
    });
    tb.appendChild(tr);
  });
})();
function escapeHtml(s){return s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;');}
</script>
</body>
</html>
"""


if __name__ == "__main__":
    sys.exit(main(sys.argv))