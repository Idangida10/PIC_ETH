#!/usr/bin/env python3
"""Render the PIC_ETH firmware manual (Markdown subset) to PDF with ReportLab.

Usage:  python md2pdf.py PIC_ETH_Firmware_Manual.md [output.pdf]

Supported Markdown: # .. #### headings, paragraphs, `code`, **bold**, bullet and
numbered lists, pipe tables, fenced code blocks. Requires the reportlab package.
"""
import re
import sys
from xml.sax.saxutils import escape

from reportlab.lib import colors
from reportlab.lib.enums import TA_LEFT
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.units import mm
from reportlab.pdfbase.pdfmetrics import stringWidth
from reportlab.platypus import (BaseDocTemplate, Frame, KeepTogether, PageTemplate, Paragraph,
                                Preformatted, Spacer, Table, TableStyle, ListFlowable, ListItem)

PAGE_W, PAGE_H = A4
MARGIN_L = MARGIN_R = 18 * mm
MARGIN_T = 20 * mm
MARGIN_B = 18 * mm
TEXT_W = PAGE_W - MARGIN_L - MARGIN_R

INK = colors.HexColor("#1a1a1a")
GREY = colors.HexColor("#666666")
RULE = colors.HexColor("#b0b0b0")
HEAD_BG = colors.HexColor("#e8e8e8")
CODE_BG = colors.HexColor("#f3f3f3")

BASE = ParagraphStyle("base", fontName="Helvetica", fontSize=9.2, leading=12.4, textColor=INK,
                      alignment=TA_LEFT, spaceAfter=4)
STYLES = {
    "title": ParagraphStyle("title", parent=BASE, fontName="Helvetica-Bold", fontSize=20, leading=24, spaceAfter=6),
    "h2": ParagraphStyle("h2", parent=BASE, fontName="Helvetica-Bold", fontSize=13.5, leading=17,
                         spaceBefore=12, spaceAfter=5, keepWithNext=1),
    "h3": ParagraphStyle("h3", parent=BASE, fontName="Helvetica-Bold", fontSize=11, leading=14,
                         spaceBefore=9, spaceAfter=4, keepWithNext=1),
    "h4": ParagraphStyle("h4", parent=BASE, fontName="Helvetica-Bold", fontSize=9.8, leading=13,
                         spaceBefore=7, spaceAfter=3, keepWithNext=1),
    "body": BASE,
    "subtitle": ParagraphStyle("subtitle", parent=BASE, textColor=GREY, spaceAfter=10),
    "cell": ParagraphStyle("cell", parent=BASE, fontSize=8.2, leading=10.4, spaceAfter=0),
    "cellh": ParagraphStyle("cellh", parent=BASE, fontName="Helvetica-Bold", fontSize=8.2, leading=10.4,
                            spaceAfter=0),
    "code": ParagraphStyle("code", parent=BASE, fontName="Courier", fontSize=7.6, leading=9.6),
    "li": ParagraphStyle("li", parent=BASE, spaceAfter=2),
}

DOC_TITLE = "PIC_ETH Firmware Manual"
HEADER_RIGHT = ""      # "PIC_ETH-FW-MAN rev D, firmware 1.1.0", taken from the document line
FW_VERSION = ""


def inline(text):
    """Markdown inline markup -> ReportLab paragraph markup."""
    parts = re.split(r"(`[^`]*`)", text)
    out = []
    for p in parts:
        if p.startswith("`") and p.endswith("`") and len(p) >= 2:
            out.append('<font face="Courier" size="8.4">%s</font>' % escape(p[1:-1]))
        else:
            s = escape(p)
            s = re.sub(r"\*\*(.+?)\*\*", r"<b>\1</b>", s)
            out.append(s)
    return "".join(out)


def split_row(line):
    line = line.strip()
    if line.startswith("|"):
        line = line[1:]
    if line.endswith("|"):
        line = line[:-1]
    # split on | not inside backticks; "\|" is a literal | (GitHub table escape)
    cells, cur, in_code = [], "", False
    k = 0
    while k < len(line):
        ch = line[k]
        if ch == "\\" and line[k + 1:k + 2] == "|":
            cur += "|"
            k += 2
            continue
        if ch == "`":
            in_code = not in_code
        if ch == "|" and not in_code:
            cells.append(cur.strip())
            cur = ""
        else:
            cur += ch
        k += 1
    cells.append(cur.strip())
    return cells


def make_table(rows):
    header, body = rows[0], rows[1:]
    ncol = len(header)
    # Column widths: every column gets at least its longest unbreakable word, the
    # rest of the text width is shared by content length.
    pad = 8.0

    def word_w(text, bold):
        best = 0.0
        for w in re.split(r"\s+", re.sub(r"[`*]", "", text)):
            font = "Helvetica-Bold" if bold else "Helvetica"
            best = max(best, stringWidth(w, font, 8.2))
        return best

    mins, weights = [], []
    for c in range(ncol):
        cells = [r[c] if c < len(r) else "" for r in rows]
        mins.append(max(word_w(cells[0], True), max(word_w(x, False) for x in cells)) + pad)
        lengths = [len(x) for x in cells]
        longest = max(lengths) if lengths else 1
        avg = sum(lengths) / max(1, len(lengths))
        weights.append(max(3.0, min(70.0, 0.6 * longest + 0.4 * avg)))
    spare = TEXT_W - sum(mins)
    if spare > 0:
        total = sum(weights)
        widths = [m + spare * w / total for m, w in zip(mins, weights)]
    else:
        widths = [TEXT_W * m / sum(mins) for m in mins]
    data = [[Paragraph(inline(h), STYLES["cellh"]) for h in header]]
    for r in body:
        r = (r + [""] * ncol)[:ncol]
        data.append([Paragraph(inline(c), STYLES["cell"]) for c in r])
    t = Table(data, colWidths=widths, repeatRows=1, hAlign="LEFT")
    t.setStyle(TableStyle([
        ("BACKGROUND", (0, 0), (-1, 0), HEAD_BG),
        ("GRID", (0, 0), (-1, -1), 0.4, RULE),
        ("VALIGN", (0, 0), (-1, -1), "TOP"),
        ("LEFTPADDING", (0, 0), (-1, -1), 3.5),
        ("RIGHTPADDING", (0, 0), (-1, -1), 3.5),
        ("TOPPADDING", (0, 0), (-1, -1), 2.2),
        ("BOTTOMPADDING", (0, 0), (-1, -1), 2.6),
    ]))
    return t


def code_block(lines):
    # wrap very long lines so they stay inside the page
    size = STYLES["code"].fontSize
    max_chars = int((TEXT_W - 12) / stringWidth("M", "Courier", size))
    wrapped = []
    for ln in lines:
        while len(ln) > max_chars:
            cut = max(ln.rfind(",", 0, max_chars), ln.rfind(" ", 0, max_chars))
            cut = cut + 1 if cut > max_chars // 2 else max_chars
            wrapped.append(ln[:cut].rstrip())
            ln = "    " + ln[cut:].lstrip()
        wrapped.append(ln)
    p = Preformatted("\n".join(wrapped), STYLES["code"])
    t = Table([[p]], colWidths=[TEXT_W], hAlign="LEFT")
    t.setStyle(TableStyle([
        ("BACKGROUND", (0, 0), (-1, -1), CODE_BG),
        ("BOX", (0, 0), (-1, -1), 0.4, RULE),
        ("LEFTPADDING", (0, 0), (-1, -1), 5),
        ("RIGHTPADDING", (0, 0), (-1, -1), 5),
        ("TOPPADDING", (0, 0), (-1, -1), 4),
        ("BOTTOMPADDING", (0, 0), (-1, -1), 4),
    ]))
    return t


def parse(md_text):
    story = []
    lines = md_text.splitlines()
    i = 0
    first_h1 = True
    pending_heading = None
    while i < len(lines):
        line = lines[i]
        s = line.strip()
        if not s:
            i += 1
            continue
        if s.startswith("```"):
            i += 1
            block = []
            while i < len(lines) and not lines[i].strip().startswith("```"):
                block.append(lines[i])
                i += 1
            i += 1
            story.append(code_block(block))
            story.append(Spacer(1, 4))
            continue
        m = re.match(r"^(#{1,4})\s+(.*)$", s)
        if m:
            level = len(m.group(1))
            text = inline(m.group(2))
            if level == 1 and first_h1:
                story.append(Paragraph(text, STYLES["title"]))
                first_h1 = False
                # the following paragraph is the document line
                j = i + 1
                while j < len(lines) and not lines[j].strip():
                    j += 1
                if j < len(lines) and not lines[j].lstrip().startswith(("#", "|", "-", "`")):
                    story.append(Paragraph(inline(lines[j].strip()), STYLES["subtitle"]))
                    i = j + 1
                    continue
            else:
                style = {1: "h2", 2: "h2", 3: "h3", 4: "h4"}[level]
                story.append(Paragraph(text, STYLES[style]))
            i += 1
            continue
        if s.startswith("|"):
            rows = []
            while i < len(lines) and lines[i].strip().startswith("|"):
                cells = split_row(lines[i])
                if not all(re.match(r"^:?-{2,}:?$", c) for c in cells if c):
                    rows.append(cells)
                i += 1
            story.append(make_table(rows))
            story.append(Spacer(1, 6))
            continue
        if re.match(r"^(-|\d+\.)\s+", s):
            numbered = bool(re.match(r"^\d+\.", s))
            items = []
            while i < len(lines):
                t = lines[i].strip()
                mm_ = re.match(r"^(-|\d+\.)\s+(.*)$", t)
                if mm_:
                    items.append(mm_.group(2))
                elif t and items and lines[i].startswith("  "):
                    items[-1] += " " + t           # continuation line
                else:
                    break
                i += 1
            flow = ListFlowable([ListItem(Paragraph(inline(x), STYLES["li"]), leftIndent=12) for x in items],
                                bulletType="1" if numbered else "bullet", start="1" if numbered else None,
                                bulletFontSize=8 if not numbered else 9, leftIndent=14,
                                bulletFontName="Helvetica")
            story.append(flow)
            story.append(Spacer(1, 3))
            continue
        # paragraph: join following non-empty, non-special lines
        para = [s]
        i += 1
        while i < len(lines):
            t = lines[i].strip()
            if not t or t.startswith(("#", "|", "```")) or re.match(r"^(-|\d+\.)\s+", t):
                break
            para.append(t)
            i += 1
        story.append(Paragraph(inline(" ".join(para)), STYLES["body"]))
    return story


def on_page(canvas, doc):
    canvas.saveState()
    canvas.setStrokeColor(RULE)
    canvas.setLineWidth(0.5)
    canvas.line(MARGIN_L, PAGE_H - MARGIN_T + 6 * mm, PAGE_W - MARGIN_R, PAGE_H - MARGIN_T + 6 * mm)
    canvas.line(MARGIN_L, MARGIN_B - 6 * mm, PAGE_W - MARGIN_R, MARGIN_B - 6 * mm)
    canvas.setFont("Helvetica", 7.5)
    canvas.setFillColor(GREY)
    canvas.drawString(MARGIN_L, PAGE_H - MARGIN_T + 8 * mm, DOC_TITLE)
    canvas.drawRightString(PAGE_W - MARGIN_R, PAGE_H - MARGIN_T + 8 * mm, HEADER_RIGHT)
    canvas.drawString(MARGIN_L, MARGIN_B - 10 * mm, "PIC_ETH")
    canvas.drawRightString(PAGE_W - MARGIN_R, MARGIN_B - 10 * mm, "Page %d" % doc.page)
    canvas.restoreState()


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else "PIC_ETH_Firmware_Manual.md"
    dst = sys.argv[2] if len(sys.argv) > 2 else re.sub(r"\.md$", ".pdf", src)
    global HEADER_RIGHT, FW_VERSION
    with open(src, encoding="utf-8") as f:
        text = f.read()
    m = re.search(r"Document\s+([\w-]+),\s*revision\s+(\w+),\s*firmware\s+([\d.]+)", text)
    if m:
        HEADER_RIGHT = "%s rev %s, firmware %s" % (m.group(1), m.group(2), m.group(3))
        FW_VERSION = m.group(3)
    story = parse(text)
    doc = BaseDocTemplate(dst, pagesize=A4, leftMargin=MARGIN_L, rightMargin=MARGIN_R,
                          topMargin=MARGIN_T, bottomMargin=MARGIN_B, title=DOC_TITLE,
                          author="PIC_ETH", subject="Firmware " + FW_VERSION)
    frame = Frame(MARGIN_L, MARGIN_B, TEXT_W, PAGE_H - MARGIN_T - MARGIN_B, id="body",
                  leftPadding=0, rightPadding=0, topPadding=0, bottomPadding=0)
    doc.addPageTemplates([PageTemplate(id="page", frames=[frame], onPage=on_page)])
    doc.build(story)
    print("wrote", dst)


if __name__ == "__main__":
    main()
