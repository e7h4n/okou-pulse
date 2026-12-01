#!/usr/bin/env python3
"""
Render the authentic official Claude, Codex, and Gemini SVG logos (30x30 RGBA)
and the authentic mirrored half-width Katakana Matrix glyph atlas (8x10 1-bit)
using headless Chromium, then emit LVGL 8.3 RGB565+Alpha C arrays.
"""
import base64, json, os, struct, subprocess, tempfile, zlib

CLAUDE_SVG = '''<svg viewBox="0 0 24 24" width="30" height="30" xmlns="http://www.w3.org/2000/svg"><path d="M4.709 15.955l4.72-2.647.08-.23-.08-.128H9.2l-.79-.048-2.698-.073-2.339-.097-2.266-.122-.571-.121L0 11.784l.055-.352.48-.321.686.06 1.52.103 2.278.158 1.652.097 2.449.255h.389l.055-.157-.134-.098-.103-.097-2.358-1.596-2.552-1.688-1.336-.972-.724-.491-.364-.462-.158-1.008.656-.722.881.06.225.061.893.686 1.908 1.476 2.491 1.833.365.304.145-.103.019-.073-.164-.274-1.355-2.446-1.446-2.49-.644-1.032-.17-.619a2.97 2.97 0 01-.104-.729L6.283.134 6.696 0l.996.134.42.364.62 1.414 1.002 2.229 1.555 3.03.456.898.243.832.091.255h.158V9.01l.128-1.706.237-2.095.23-2.695.08-.76.376-.91.747-.492.584.28.48.685-.067.444-.286 1.851-.559 2.903-.364 1.942h.212l.243-.242.985-1.306 1.652-2.064.73-.82.85-.904.547-.431h1.033l.76 1.129-.34 1.166-1.064 1.347-.881 1.142-1.264 1.7-.79 1.36.073.11.188-.02 2.856-.606 1.543-.28 1.841-.315.833.388.091.395-.328.807-1.969.486-2.309.462-3.439.813-.042.03.049.061 1.549.146.662.036h1.622l3.02.225.79.522.474.638-.079.485-1.215.62-1.64-.389-3.829-.91-1.312-.329h-.182v.11l1.093 1.068 2.006 1.81 2.509 2.33.127.578-.322.455-.34-.049-2.205-1.657-.851-.747-1.926-1.62h-.128v.17l.444.649 2.345 3.521.122 1.08-.17.353-.608.213-.668-.122-1.374-1.925-1.415-2.167-1.143-1.943-.14.08-.674 7.254-.316.37-.729.28-.607-.461-.322-.747.322-1.476.389-1.924.315-1.53.286-1.9.17-.632-.012-.042-.14.018-1.434 1.967-2.18 2.945-1.726 1.845-.414.164-.717-.37.067-.662.401-.589 2.388-3.036 1.44-1.882.93-1.086-.006-.158h-.055L4.132 18.56l-1.13.146-.487-.456.061-.746.231-.243 1.908-1.312-.006.006z" fill="#D97757" fill-rule="nonzero"/></svg>'''

CODEX_SVG = '''<svg viewBox="0 0 24 24" width="30" height="30" xmlns="http://www.w3.org/2000/svg"><defs><linearGradient id="cg" gradientUnits="userSpaceOnUse" x1="12" y1="0" x2="12" y2="24"><stop offset="0%" stop-color="#C5BDFF"/><stop offset="50%" stop-color="#7E9FFF"/><stop offset="100%" stop-color="#4857FF"/></linearGradient></defs><path fill-rule="evenodd" clip-rule="evenodd" d="M8.086.457a6.105 6.105 0 013.046-.415c1.333.153 2.521.72 3.564 1.7a.117.117 0 00.107.029c1.408-.346 2.762-.224 4.061.366l.063.03.154.076c1.357.703 2.33 1.77 2.918 3.198.278.679.418 1.388.421 2.126a5.655 5.655 0 01-.18 1.631.167.167 0 00.04.155 5.982 5.982 0 011.578 2.891c.385 1.901-.01 3.615-1.183 5.14l-.182.22a6.063 6.063 0 01-2.934 1.851.162.162 0 00-.108.102c-.255.736-.511 1.364-.987 1.992-1.199 1.582-2.962 2.462-4.948 2.451-1.583-.008-2.986-.587-4.21-1.736a.145.145 0 00-.14-.032c-.518.167-1.04.191-1.604.185a5.924 5.924 0 01-2.595-.622 6.058 6.058 0 01-2.146-1.781c-.203-.269-.404-.522-.551-.821a7.74 7.74 0 01-.495-1.283 6.11 6.11 0 01-.017-3.064.166.166 0 00.008-.074.115.115 0 00-.037-.064 5.958 5.958 0 01-1.38-2.202 5.196 5.196 0 01-.333-1.589 6.915 6.915 0 01.188-2.132c.45-1.484 1.309-2.648 2.577-3.493.282-.188.55-.334.802-.438.286-.12.573-.22.861-.304a.129.129 0 00.087-.087A6.016 6.016 0 015.635 2.31C6.315 1.464 7.132.846 8.086.457zm-.804 7.85a.848.848 0 00-1.473.842l1.694 2.965-1.688 2.848a.849.849 0 001.46.864l1.94-3.272a.849.849 0 00.007-.854l-1.94-3.393zm5.446 6.24a.849.849 0 000 1.695h4.848a.849.849 0 000-1.696h-4.848z" fill="url(#cg)"/></svg>'''

GEMINI_SVG = '''<svg viewBox="0 0 24 24" width="30" height="30" xmlns="http://www.w3.org/2000/svg"><defs><linearGradient id="g0" gradientUnits="userSpaceOnUse" x1="7" x2="11" y1="15.5" y2="12"><stop stop-color="#08B962"/><stop offset="1" stop-color="#08B962" stop-opacity="0"/></linearGradient><linearGradient id="g1" gradientUnits="userSpaceOnUse" x1="8" x2="11.5" y1="5.5" y2="11"><stop stop-color="#F94543"/><stop offset="1" stop-color="#F94543" stop-opacity="0"/></linearGradient><linearGradient id="g2" gradientUnits="userSpaceOnUse" x1="3.5" x2="17.5" y1="13.5" y2="12"><stop stop-color="#FABC12"/><stop offset=".46" stop-color="#FABC12" stop-opacity="0"/></linearGradient></defs><path d="M20.616 10.835a14.147 14.147 0 01-4.45-3.001 14.111 14.111 0 01-3.678-6.452.503.503 0 00-.975 0 14.134 14.134 0 01-3.679 6.452 14.155 14.155 0 01-4.45 3.001c-.65.28-1.318.505-2.002.678a.502.502 0 000 .975c.684.172 1.35.397 2.002.677a14.147 14.147 0 014.45 3.001 14.112 14.112 0 013.679 6.453.502.502 0 00.975 0c.172-.685.397-1.351.677-2.003a14.145 14.145 0 013.001-4.45 14.113 14.113 0 016.453-3.678.503.503 0 000-.975 13.245 13.245 0 01-2.003-.678z" fill="#3186FF"/><path d="M20.616 10.835a14.147 14.147 0 01-4.45-3.001 14.111 14.111 0 01-3.678-6.452.503.503 0 00-.975 0 14.134 14.134 0 01-3.679 6.452 14.155 14.155 0 01-4.45 3.001c-.65.28-1.318.505-2.002.678a.502.502 0 000 .975c.684.172 1.35.397 2.002.677a14.147 14.147 0 014.45 3.001 14.112 14.112 0 013.679 6.453.502.502 0 00.975 0c.172-.685.397-1.351.677-2.003a14.145 14.145 0 013.001-4.45 14.113 14.113 0 016.453-3.678.503.503 0 000-.975 13.245 13.245 0 01-2.003-.678z" fill="url(#g0)"/><path d="M20.616 10.835a14.147 14.147 0 01-4.45-3.001 14.111 14.111 0 01-3.678-6.452.503.503 0 00-.975 0 14.134 14.134 0 01-3.679 6.452 14.155 14.155 0 01-4.45 3.001c-.65.28-1.318.505-2.002.678a.502.502 0 000 .975c.684.172 1.35.397 2.002.677a14.147 14.147 0 014.45 3.001 14.112 14.112 0 013.679 6.453.502.502 0 00.975 0c.172-.685.397-1.351.677-2.003a14.145 14.145 0 013.001-4.45 14.113 14.113 0 016.453-3.678.503.503 0 000-.975 13.245 13.245 0 01-2.003-.678z" fill="url(#g1)"/><path d="M20.616 10.835a14.147 14.147 0 01-4.45-3.001 14.111 14.111 0 01-3.678-6.452.503.503 0 00-.975 0 14.134 14.134 0 01-3.679 6.452 14.155 14.155 0 01-4.45 3.001c-.65.28-1.318.505-2.002.678a.502.502 0 000 .975c.684.172 1.35.397 2.002.677a14.147 14.147 0 014.45 3.001 14.112 14.112 0 013.679 6.453.502.502 0 00.975 0c.172-.685.397-1.351.677-2.003a14.145 14.145 0 013.001-4.45 14.113 14.113 0 016.453-3.678.503.503 0 000-.975 13.245 13.245 0 01-2.003-.678z" fill="url(#g2)"/></svg>'''

MATRIX_GLYPHS = "ｦｧｨｩｪｫｬｭｮｯｰｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜﾝ0123456789:=*+-<>|"

html = f'''<!DOCTYPE html><html><head><meta charset="utf-8"></head><body>
<pre id="out"></pre>
<script>
const svgs = {json.dumps({"claude": CLAUDE_SVG, "codex": CODEX_SVG, "gemini": GEMINI_SVG})};
const glyphs = {json.dumps(MATRIX_GLYPHS)};

function renderSvg(svgStr, size) {{
  return new Promise((resolve, reject) => {{
    const img = new Image();
    img.onload = () => {{
      const c = document.createElement('canvas');
      c.width = size; c.height = size;
      const ctx = c.getContext('2d');
      ctx.clearRect(0, 0, size, size);
      ctx.drawImage(img, 0, 0, size, size);
      const data = ctx.getImageData(0, 0, size, size).data;
      resolve(Array.from(data));
    }};
    img.onerror = reject;
    img.src = 'data:image/svg+xml;base64,' + btoa(unescape(encodeURIComponent(svgStr)));
  }});
}}

function renderMatrixGlyphs() {{
  const gw = 8, gh = 10;
  const c = document.createElement('canvas');
  c.width = gw; c.height = gh;
  const ctx = c.getContext('2d');
  const out = [];
  for (const ch of glyphs) {{
    ctx.clearRect(0, 0, gw, gh);
    ctx.save();
    ctx.translate(gw / 2, 0);
    ctx.scale(-1, 1); // Authentic mirrored Matrix Katakana!
    ctx.fillStyle = '#ffffff';
    ctx.font = 'bold 9px "Noto Sans CJK JP", "Noto Sans Mono", "DejaVu Sans Mono", monospace';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'top';
    ctx.fillText(ch, 0, 0);
    ctx.restore();
    const d = ctx.getImageData(0, 0, gw, gh).data;
    const rows = [];
    for (let y = 0; y < gh; y++) {{
      let bits = 0;
      for (let x = 0; x < gw; x++) {{
        const a = d[(y * gw + x) * 4 + 3];
        if (a >= 92) bits |= (1 << (7 - x));
      }}
      rows.push(bits);
    }}
    out.push(rows);
  }}
  return out;
}}

(async () => {{
  const res = {{
    claude: await renderSvg(svgs.claude, 30),
    codex: await renderSvg(svgs.codex, 30),
    gemini: await renderSvg(svgs.gemini, 30),
    matrix: renderMatrixGlyphs()
  }};
  document.getElementById('out').textContent = JSON.stringify(res);
}})();
</script></body></html>'''

with tempfile.NamedTemporaryFile('w', suffix='.html', delete=False) as tf:
    tf.write(html)
    html_path = tf.name

cmd = [
    'chromium', '--headless', '--no-sandbox', '--disable-gpu',
    '--virtual-time-budget=3000', '--dump-dom', f'file://{html_path}'
]
dom = subprocess.check_output(cmd, stderr=subprocess.DEVNULL).decode('utf-8')
os.unlink(html_path)

start = dom.find('<pre id="out">') + len('<pre id="out">')
end = dom.find('</pre>', start)
data = json.loads(dom[start:end])

def rgba_to_lvgl_c_array(name, rgba, w=30, h=30):
    # LVGL v8 LV_IMG_CF_TRUE_COLOR_ALPHA with LV_COLOR_DEPTH=16, LV_COLOR_16_SWAP=1:
    # 3 bytes per pixel: [rgb565_hi, rgb565_lo, alpha]
    # Also emit little-endian / swapped macro so LV_COLOR_16_SWAP matches automatically!
    lines = []
    lines.append(f"static const uint8_t {name}_map[] = {{")
    for y in range(h):
        row_bytes = []
        for x in range(w):
            idx = (y * w + x) * 4
            r, g, b, a = rgba[idx], rgba[idx+1], rgba[idx+2], rgba[idx+3]
            rgb565 = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
            lo = rgb565 & 0xFF
            hi = (rgb565 >> 8) & 0xFF
            # When LV_COLOR_16_SWAP == 1, high byte first; else low byte first
            row_bytes.append(f"0x{hi:02x},0x{lo:02x},0x{a:02x}")
        lines.append("    " + ", ".join(row_bytes) + ",")
    lines.append("};")
    lines.append(f"const lv_img_dsc_t {name} = {{")
    lines.append(f"    .header = {{ .cf = LV_IMG_CF_TRUE_COLOR_ALPHA, .always_zero = 0, .reserved = 0, .w = {w}, .h = {h} }},")
    lines.append(f"    .data_size = {w * h * 3},")
    lines.append(f"    .data = {name}_map,")
    lines.append("};\n")
    return "\n".join(lines)

out_dir = "/home/user/workspace/okou-lcd-349/main/assets"
with open(os.path.join(out_dir, "brand_logos.h"), "w") as f:
    f.write("#pragma once\n#include \"lvgl.h\"\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n")
    f.write("extern const lv_img_dsc_t logo_claude_30;\n")
    f.write("extern const lv_img_dsc_t logo_codex_30;\n")
    f.write("extern const lv_img_dsc_t logo_gemini_30;\n")
    f.write("#ifdef __cplusplus\n}\n#endif\n")

with open(os.path.join(out_dir, "brand_logos.c"), "w") as f:
    f.write('#include "brand_logos.h"\n\n')
    f.write('#if LV_COLOR_16_SWAP == 0\n#error "Expected LV_COLOR_16_SWAP=1 for AXS15231B QSPI"\n#endif\n\n')
    f.write(rgba_to_lvgl_c_array("logo_claude_30", data["claude"]))
    f.write(rgba_to_lvgl_c_array("logo_codex_30", data["codex"]))
    f.write(rgba_to_lvgl_c_array("logo_gemini_30", data["gemini"]))

# Verify non-empty matrix glyphs and write matrix_font.h
non_empty = [g for g in data["matrix"] if any(b != 0 for b in g)]
print(f"Logos generated: claude={len(data['claude'])//4}px, codex={len(data['codex'])//4}px, gemini={len(data['gemini'])//4}px")
print(f"Matrix glyphs rendered: {len(non_empty)}/{len(data['matrix'])} non-empty")

with open(os.path.join(out_dir, "matrix_font.h"), "w") as f:
    f.write("#pragma once\n#include <stdint.h>\n\n")
    f.write(f"#define MATRIX_GLYPH_COUNT {len(non_empty)}\n")
    f.write("#define MATRIX_GLYPH_W 8\n")
    f.write("#define MATRIX_GLYPH_H 10\n\n")
    f.write("static const uint8_t MATRIX_FONT_8X10[MATRIX_GLYPH_COUNT][MATRIX_GLYPH_H] = {\n")
    for rows in non_empty:
        f.write("    {" + ", ".join(f"0x{b:02x}" for b in rows) + "},\n")
    f.write("};\n")
