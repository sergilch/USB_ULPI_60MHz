# Bench guide build tools

Regenerate `../bench_guide.docx` and the drawn figures in `../img/` (Python 3, `rsvg-convert`, Node.js).

```sh
npm install                                   # docx (npm)
python3 figs.py /tmp/fig ../../../../easyeda/PCB/1.png   # SVGs; arg 2 = PCB preview for fig3
for f in /tmp/fig/fig[1245]_*.svg; do rsvg-convert -z 1.6 $f -o ../img/$(basename ${f%.svg}).png; done
rsvg-convert -z 1.0 /tmp/fig/fig3_board.svg -o ../img/fig3_board.png
node md2docx.js ../bench_guide.md ../bench_guide.docx
```

`md2docx.js` handles only the Markdown subset the guide uses (headings, paragraphs, lists,
tables, code blocks, quotes, images with a caption line). `fig6_eye_example.png` comes from the
scope emulator and the `ui_*.png` screenshots from `win/afeui/shots`; they are not generated here.
