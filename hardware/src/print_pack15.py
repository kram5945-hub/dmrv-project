"""Розкладка великих векторних PDF (схема, схема підключення) на сторінки А4 для друку без втрати якості."""
import numpy as np
from PIL import Image
from pypdf import PdfReader, PdfWriter, PageObject, Transformation

MM = 72 / 25.4
OUT = '/home/claude/out'


def trim(png, box, pad=0.006):
    """Уточнити прямокутник (частки сторінки, верх-лівий початок) за непорожнім вмістом PNG."""
    im = np.asarray(Image.open(png).convert('L'))
    H, W = im.shape
    x0, y0, x1, y1 = box
    sub = im[int(y0 * H):int(y1 * H), int(x0 * W):int(x1 * W)]
    ys, xs = np.where(sub < 200)
    if len(xs) == 0:
        return box
    return (max(0, x0 + xs.min() / W - pad), max(0, y0 + ys.min() / H - pad),
            min(1, x0 + xs.max() / W + pad), min(1, y0 + ys.max() / H + pad))


def build(src_pdf, png, pages, out_pdf, landscape=True, max_scale=1.4):
    src = PdfReader(src_pdf).pages[0]
    PW, PH = float(src.mediabox.width), float(src.mediabox.height)
    w = PdfWriter()
    AW, AH = (297 * MM, 210 * MM) if landscape else (210 * MM, 297 * MM)
    m = 10 * MM
    for regions in pages:
        regions = [trim(png, r) for r in regions]
        sizes = [((r[2] - r[0]) * PW, (r[3] - r[1]) * PH) for r in regions]
        gap = 6 * MM
        s = min(max_scale, (AW - 2 * m) / max(sw for sw, _ in sizes),
                (AH - 2 * m - gap * (len(sizes) - 1)) / sum(sh for _, sh in sizes))
        page = PageObject.create_blank_page(width=AW, height=AH)
        ytop = AH - m
        for r, (sw, sh) in zip(regions, sizes):
            # вирізати регіон: копія сторінки з обрізкою
            p = PdfReader(src_pdf).pages[0]
            x0, y0 = r[0] * PW, PH - r[3] * PH          # PDF: початок унизу
            p.mediabox.lower_left = (x0, y0)
            p.mediabox.upper_right = (x0 + sw, y0 + sh)
            p.cropbox.lower_left = (x0, y0)
            p.cropbox.upper_right = (x0 + sw, y0 + sh)
            tx = m + ((AW - 2 * m) - sw * s) / 2 - x0 * s
            ty = ytop - sh * s - y0 * s
            page.merge_transformed_page(p, Transformation().scale(s).translate(tx, ty), over=True, expand=False)
            ytop -= sh * s + gap
        w.add_page(page)
        print(out_pdf.split('/')[-1], 'scale', round(s, 2))
    w.write(out_pdf)


# Принципова схема v0.15 — по 1–2 розділи на сторінку
build(f'{OUT}/DMRV schema v0.15.pdf', f'{OUT}/DMRV schema v0.15.png', [
    [(0.0, 0.02, 0.45, 0.25), (0.0, 0.34, 0.45, 0.59)],      # 1 Живлення, 4 MAP
    [(0.0, 0.60, 0.45, 0.76), (0.0, 0.77, 0.56, 0.97)],      # 5 ДМРВ, 6 RPM
    [(0.50, 0.02, 1.0, 0.19), (0.58, 0.27, 1.0, 0.51)],      # 2 Контролер, 3 АЦП
    [(0.58, 0.59, 1.0, 0.82), (0.58, 0.82, 1.0, 0.93)],      # 7 Вихід G19 + SA1, примітки
], f'{OUT}/DMRV schema v0.15 A4.pdf')

