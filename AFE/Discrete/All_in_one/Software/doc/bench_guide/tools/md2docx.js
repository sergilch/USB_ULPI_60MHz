// restricted Markdown (this guide) -> docx
const fs = require("fs"), path = require("path");
const d = require("docx");
const [src, out] = process.argv.slice(2);
const base = path.dirname(src);
const L = fs.readFileSync(src, "utf8").split("\n");
const FONT = "Arial", MONO = "Consolas";
const W = 9638;                          // A4 text width at 2 cm margins (DXA)
function pngSize(b) { return [b.readUInt32BE(16), b.readUInt32BE(20)]; }
function runs(t, o = {}) {
  const out = [];
  const re = /(\*\*[^*]+\*\*|`[^`]+`)/g;
  let last = 0, m;
  while ((m = re.exec(t))) {
    if (m.index > last) out.push(new d.TextRun({ text: t.slice(last, m.index), ...o }));
    const s = m[0];
    if (s.startsWith("**")) out.push(new d.TextRun({ text: s.slice(2, -2), bold: true, ...o }));
    else out.push(new d.TextRun({ text: s.slice(1, -1), font: MONO, size: (o.size || 21) - 2, ...o, font: MONO }));
    last = m.index + s.length;
  }
  if (last < t.length) out.push(new d.TextRun({ text: t.slice(last), ...o }));
  return out;
}
const body = [];
let numInst = 0, inNum = false;
let i = 0, fig = 0;
const cellBorder = { style: d.BorderStyle.SINGLE, size: 4, color: "B0B7C3" };
const borders = { top: cellBorder, bottom: cellBorder, left: cellBorder, right: cellBorder };
while (i < L.length) {
  const l = L[i];
  if (!l.trim()) { i++; continue; }
  if (!/^\s*(- |\d+\. )/.test(l)) inNum = false;
  let m;
  if ((m = l.match(/^(#{1,3}) (.*)/))) {
    const lvl = m[1].length;
    body.push(new d.Paragraph({ heading: [d.HeadingLevel.TITLE, d.HeadingLevel.HEADING_1, d.HeadingLevel.HEADING_2][lvl - 1], children: runs(m[2]) }));
    if (lvl === 1) body.push(new d.TableOfContents("Contents", { hyperlink: true, headingStyleRange: "1-2" }));
    i++; continue;
  }
  if (l.startsWith("```")) {
    const code = []; i++;
    while (i < L.length && !L[i].startsWith("```")) code.push(L[i++]);
    i++;
    code.forEach((c, k) => body.push(new d.Paragraph({
      children: [new d.TextRun({ text: c || " ", font: MONO, size: 17 })],
      shading: { type: d.ShadingType.CLEAR, fill: "F2F4F7", color: "auto" },
      spacing: { before: k ? 0 : 80, after: k === code.length - 1 ? 160 : 0 },
      indent: { left: 120, right: 120 } })));
    continue;
  }
  if ((m = l.match(/^!\[(.*)\]\((.*)\)/))) {
    const buf = fs.readFileSync(path.join(base, m[2]));
    const [w, h] = pngSize(buf);
    const maxw = 600, sw = Math.min(maxw, w), sh = Math.round(h * sw / w);
    const fh = Math.min(sh, 760), fw = Math.round(sw * fh / sh);
    body.push(new d.Paragraph({ alignment: d.AlignmentType.CENTER, keepNext: true, spacing: { before: 120, line: 240, lineRule: d.LineRuleType.AUTO },
      children: [new d.ImageRun({ type: "png", data: buf, transformation: { width: fw, height: fh },
        altText: { title: "Figure", description: m[1], name: path.basename(m[2]) } })] }));
    const cap = m[1].replace(/^Figure \d+: /, "");
    body.push(new d.Paragraph({ style: "Caption", children: [new d.TextRun({ text: "Figure " + (++fig) + ": ", bold: true }), ...runs(cap)] }));
    i++; continue;
  }
  if (l.startsWith("|")) {
    const rows = [];
    while (i < L.length && L[i].startsWith("|")) {
      if (!/^\|[-| :]+\|$/.test(L[i].trim())) rows.push(L[i].trim().slice(1, -1).split("|").map(s => s.trim()));
      i++;
    }
    const n = rows[0].length;
    const len = rows[0].map((_, c) => Math.max(...rows.map(r => (r[c] || "").length)));
    const wts = len.map(x => Math.max(8, Math.min(x, 60)));
    const sum = wts.reduce((a, b) => a + b);
    const cw = wts.map(x => Math.floor(W * x / sum)); cw[n - 1] += W - cw.reduce((a, b) => a + b);
    body.push(new d.Table({ width: { size: W, type: d.WidthType.DXA }, columnWidths: cw,
      rows: rows.map((r, ri) => new d.TableRow({ tableHeader: ri === 0, cantSplit: true,
        children: r.map((c, ci) => new d.TableCell({ borders, width: { size: cw[ci], type: d.WidthType.DXA },
          shading: ri === 0 ? { type: d.ShadingType.CLEAR, fill: "DCE4F0", color: "auto" } : undefined,
          margins: { top: 50, bottom: 50, left: 90, right: 90 },
          children: [new d.Paragraph({ spacing: { before: 0, after: 0 }, children: runs(c, { size: 19, bold: ri === 0 ? true : undefined }) })] })) })) }));
    body.push(new d.Paragraph({ spacing: { before: 0, after: 60 }, children: [] }));
    continue;
  }
  if (l.startsWith("> ")) {
    const t = []; while (i < L.length && L[i].startsWith(">")) t.push(L[i++].replace(/^> ?/, ""));
    body.push(new d.Paragraph({ children: runs(t.join(" ")), shading: { type: d.ShadingType.CLEAR, fill: "FDECEA", color: "auto" },
      border: { left: { style: d.BorderStyle.SINGLE, size: 24, color: "C62828", space: 8 } }, indent: { left: 200, right: 120 }, spacing: { before: 120, after: 160 } }));
    continue;
  }
  if ((m = l.match(/^(\s*)(- |\d+\. )(.*)/))) {
    const lvl = m[1].length >= 2 ? 1 : 0, num = /\d/.test(m[2]);
    if (num && lvl === 0 && !inNum) numInst++;
    if (lvl === 0) inNum = num;
    let t = m[3]; i++;
    while (i < L.length && /^\s{2,}\S/.test(L[i]) && !/^\s*(- |\d+\. )/.test(L[i])) t += " " + L[i++].trim();
    const ref = num ? { reference: "num", level: 0, instance: numInst } : { reference: "bul", level: lvl, instance: 1 };
    body.push(new d.Paragraph({ numbering: ref, spacing: { after: 60 }, children: runs(t) }));
    continue;
  }
  inNum = false;
  // paragraph
  const t = []; while (i < L.length && L[i].trim() && !/^(#|\||!\[|```|> |- |\d+\. )/.test(L[i])) t.push(L[i++].trim());
  body.push(new d.Paragraph({ children: runs(t.join(" ")) }));
}

const H = (size, before, after, color) => ({ run: { font: FONT, size, bold: true, color }, paragraph: { spacing: { before, after }, keepNext: true, keepLines: true } });
const doc = new d.Document({
  creator: "AFE Test Bench", title: "AFE Test Bench: operator guide (draft)",
  features: { updateFields: true },
  styles: {
    default: {
      document: { run: { font: FONT, size: 21 }, paragraph: { spacing: { after: 120, line: 276, lineRule: d.LineRuleType.AUTO } } },
      title: H(40, 0, 200, "1F3A5F"), heading1: H(30, 360, 140, "1F3A5F"), heading2: H(25, 240, 100, "2F5496"),
    },
    paragraphStyles: [{ id: "Caption", name: "Caption", basedOn: "Normal", run: { font: FONT, size: 18, italics: true, color: "444444" },
      paragraph: { alignment: d.AlignmentType.CENTER, spacing: { before: 60, after: 240 } } }],
  },
  numbering: { config: [
    { reference: "bul", levels: [0, 1].map(l => ({ level: l, format: d.LevelFormat.BULLET, text: l ? "–" : "•", alignment: d.AlignmentType.LEFT,
      style: { paragraph: { indent: { left: 400 + 360 * l, hanging: 260 } } } })) },
    { reference: "num", levels: [{ level: 0, format: d.LevelFormat.DECIMAL, text: "%1.", alignment: d.AlignmentType.LEFT,
      style: { paragraph: { indent: { left: 420, hanging: 300 } } } }] },
  ] },
  sections: [{
    properties: { page: { size: { width: 11906, height: 16838 }, margin: { top: 1134, bottom: 1134, left: 1134, right: 1134 } } },
    headers: { default: new d.Header({ children: [new d.Paragraph({ alignment: d.AlignmentType.RIGHT,
      children: [new d.TextRun({ text: "AFE Test Bench: operator guide (DRAFT)", size: 16, color: "888888" })] })] }) },
    footers: { default: new d.Footer({ children: [new d.Paragraph({ alignment: d.AlignmentType.CENTER,
      children: [new d.TextRun({ children: ["Page ", d.PageNumber.CURRENT, " of ", d.PageNumber.TOTAL_PAGES], size: 16, color: "888888" })] })] }) },
    children: body,
  }],
});
d.Packer.toBuffer(doc).then(b => { fs.writeFileSync(out, b); console.log("wrote", out, b.length); });
