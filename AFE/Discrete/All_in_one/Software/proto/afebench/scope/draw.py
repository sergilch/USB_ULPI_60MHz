"""afebench.scope.draw - eye diagram as SVG with an embedded density PNG (E9), no plot library"""
import base64
import struct
import zlib

import numpy as np

from .hs import density, masks


def png(rgb):
    """PNG bytes of an (h, w, 3) uint8 array"""
    h, w, _ = rgb.shape

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    raw = b"".join(b"\0" + rgb[i].tobytes() for i in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


RAMPS = ([[255, 255, 255], [150, 190, 235], [30, 80, 180], [10, 20, 80]],        # blue
         [[255, 255, 255], [250, 200, 140], [215, 110, 20], [120, 50, 0]])       # orange: the second eye


def eye_rgb(pks, vmax=0.6, ramp=0):
    h = density(pks, vmax=vmax)[::-1]           # top row = +vmax
    z = np.log1p(h) / max(np.log1p(h.max()), 1e-9)
    stops = np.array(RAMPS[ramp], float)
    x = z * 3
    i = np.minimum(x.astype(int), 2)
    f = (x - i)[..., None]
    return (stops[i] * (1 - f) + stops[i + 1] * f).astype(np.uint8)


def eye_svg(pks, template=1, title="", vmax=0.6, second=None):
    """second: packets of another eye, multiplied over the first in orange (E8)"""
    x0, y0, w, h = 60, 34, 640, 400

    def X(ui):
        return x0 + (ui + 0.5) / 2 * w

    def Y(mv):
        return y0 + (0.5 - mv * 1e-3 / (2 * vmax)) * h
    m = masks()[str(template)]
    rgb = eye_rgb(pks, vmax)
    if second:
        rgb = (rgb.astype(int) * eye_rgb(second, vmax, 1) // 255).astype(np.uint8)
    title = title.replace("&", "&amp;").replace("<", "&lt;")
    s = ['<svg xmlns="http://www.w3.org/2000/svg" width="720" height="490" font-family="sans-serif" font-size="12">',
         '<rect width="720" height="490" fill="#fff"/><text x="60" y="22" font-size="14">%s</text>' % title,
         '<image x="%d" y="%d" width="%d" height="%d" preserveAspectRatio="none" href="data:image/png;base64,%s"/>'
         % (x0, y0, w, h, base64.b64encode(png(rgb)).decode())]
    for mv in range(-600, 601, 200):
        if abs(mv) <= 1e3 * vmax:
            s.append('<line x1="%d" x2="%d" y1="%.1f" y2="%.1f" stroke="#999" stroke-width="0.5"/>'
                     '<text x="%d" y="%.1f" text-anchor="end">%d</text>' % (x0, x0 + w, Y(mv), Y(mv), x0 - 6, Y(mv) + 4, mv))
    for u in (-0.5, 0, 0.5, 1, 1.5):
        s.append('<text x="%.1f" y="%d" text-anchor="middle">%g</text>' % (X(u), y0 + h + 16, u))
    s.append('<polygon points="%s" fill="#d00" fill-opacity="0.15" stroke="#d00" stroke-width="1.5"/>'
             % " ".join("%.1f,%.1f" % (X(p[0]), Y(p[1])) for p in m["hexagon"]))
    for v in (m["peak_mV"][0], -m["peak_mV"][0]):
        s.append('<line x1="%d" x2="%d" y1="%.1f" y2="%.1f" stroke="#d00" stroke-dasharray="5,4"/>' % (x0, x0 + w, Y(v), Y(v)))
    s.append('<rect x="%d" y="%d" width="%d" height="%d" fill="none" stroke="#333"/>' % (x0, y0, w, h))
    s.append('<text x="%d" y="%d" text-anchor="middle">time [UI = 2.083 ns], template %s</text>'
             '<text transform="translate(16,%d) rotate(-90)" text-anchor="middle">V(D+) - V(D-) [mV]</text></svg>'
             % (x0 + w // 2, y0 + h + 36, template, y0 + h // 2))
    return "\n".join(s)
