// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 (Android Tablet) — Layer-Aware Renderer, 4x Lighter CPU Offscreen Bitmap Cache,
// Vector PDF Export & 2x Flattened PDF Export.

package org.unixnu.focusnotes

import android.graphics.*
import android.graphics.pdf.PdfDocument
import java.io.OutputStream
import kotlin.math.*

enum class PdfExportMode { VECTOR, FLATTENED }

data class SelectionState(
    val strokeIDs: MutableSet<String> = mutableSetOf(),
    val shapeIDs: MutableSet<String> = mutableSetOf(),
    val textIDs: MutableSet<String> = mutableSetOf(),
    val stickyIDs: MutableSet<String> = mutableSetOf(),
    val tableIDs: MutableSet<String> = mutableSetOf(),
    val imageIDs: MutableSet<String> = mutableSetOf(),
    var audioReplayTime: Double? = null
) {
    fun isEmpty(): Boolean =
        strokeIDs.isEmpty() && shapeIDs.isEmpty() && textIDs.isEmpty() &&
            stickyIDs.isEmpty() && tableIDs.isEmpty() && imageIDs.isEmpty()

    fun clear() {
        strokeIDs.clear(); shapeIDs.clear(); textIDs.clear()
        stickyIDs.clear(); tableIDs.clear(); imageIDs.clear()
    }
}

object PageRenderer {
    private val bgPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val linePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val selPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 2f
        pathEffect = DashPathEffect(floatArrayOf(8f, 6f), 0f)
    }

    fun drawPage(page: NotePage, canvas: Canvas, store: NotesStore, sel: SelectionState = SelectionState()) {
        val bounds = RectF(0f, 0f, page.width, page.height)
        bgPaint.color = page.template.bgColor
        canvas.drawRect(bounds, bgPaint)

        // 1. Imported PDF page background OR Paper/Planner/Whiteboard Template
        if (page.pdfFilename != null && page.pdfPageIndex != null) {
            val bmp = store.renderPdfPageBitmap(page.pdfFilename!!, page.pdfPageIndex!!, page.width.toInt(), page.height.toInt())
            if (bmp != null) {
                canvas.drawBitmap(bmp, null, bounds, null)
            }
        } else {
            drawTemplate(page.template, bounds, canvas)
        }

        // 2. Render each visible layer bottom-to-top
        val layers = if (page.layers.isNotEmpty()) page.layers else listOf(NoteLayer())
        val defaultLayerID = layers.first().id

        for (layer in layers) {
            if (!layer.isVisible) continue
            val lid = layer.id
            fun matches(itemLid: String?): Boolean = if (itemLid != null) itemLid == lid else lid == defaultLayerID

            for (im in page.images) if (matches(im.layerID)) {
                drawImage(im, canvas, store)
                if (sel.imageIDs.contains(im.id)) drawSelection(im.frame(), im.locked, canvas)
            }
            for (tb in page.tables) if (matches(tb.layerID)) {
                drawTable(tb, canvas)
                if (sel.tableIDs.contains(tb.id)) drawSelection(tb.frame(), tb.locked, canvas)
            }
            // Highlighters underneath pen ink (both Chisel and Round tips)
            for (st in page.strokes) if ((st.toolKind == "highlighter" || st.toolKind == "highlighter_round") && matches(st.layerID)) {
                val dim = isDimmedForAudio(st, sel.audioReplayTime)
                drawStroke(st, canvas, dim)
                if (sel.strokeIDs.contains(st.id)) drawSelection(st.boundingBox(), st.locked, canvas)
            }
            for (sh in page.shapes) if (matches(sh.layerID)) {
                drawShape(sh, canvas)
                if (sel.shapeIDs.contains(sh.id)) drawSelection(sh.boundingBox(), sh.locked, canvas)
            }
            // Pen & Graphite Pencil strokes
            for (st in page.strokes) if (st.toolKind != "highlighter" && st.toolKind != "highlighter_round" && st.toolKind != "tape" && matches(st.layerID)) {
                val dim = isDimmedForAudio(st, sel.audioReplayTime)
                drawStroke(st, canvas, dim)
                if (sel.strokeIDs.contains(st.id)) drawSelection(st.boundingBox(), st.locked, canvas)
            }
            for (stk in page.stickies) if (matches(stk.layerID)) {
                drawSticky(stk, canvas)
                if (sel.stickyIDs.contains(stk.id)) drawSelection(stk.frame(), stk.locked, canvas)
            }
            for (box in page.textBoxes) if (matches(box.layerID)) {
                drawTextBox(box, canvas)
                if (sel.textIDs.contains(box.id)) drawSelection(box.frame(), box.locked, canvas)
            }
            // Study Tape sits on top to mask answers/text until tapped to peek!
            for (st in page.strokes) if (st.toolKind == "tape" && matches(st.layerID)) {
                drawStroke(st, canvas, false)
                if (sel.strokeIDs.contains(st.id)) drawSelection(st.boundingBox(), st.locked, canvas)
            }
        }
    }

    private fun isDimmedForAudio(s: InkStroke, playTime: Double?): Boolean {
        val t = playTime ?: return false
        val off = s.audioOffsetSec ?: return false
        return off > t
    }

    /// 4x Lighter CPU offscreen Bitmap backing cache (capped at 2800px max dim for wide Whiteboards).
    fun renderOffscreenCache(page: NotePage, scale: Float, store: NotesStore, sel: SelectionState): Bitmap? {
        val clamped = max(0.8f, min(2.0f, scale))
        val rawMax = max(page.width, page.height) * clamped
        val effScale = if (rawMax > 2800f) clamped * (2800f / rawMax) else clamped
        val w = max(1, (page.width * effScale).roundToInt())
        val h = max(1, (page.height * effScale).roundToInt())
        return try {
            val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
            val c = Canvas(bmp)
            c.scale(effScale, effScale)
            drawPage(page, c, store, sel)
            bmp
        } catch (_: OutOfMemoryError) {
            null
        }
    }

    private fun drawSelection(r: RectF, locked: Boolean, canvas: Canvas) {
        selPaint.color = if (locked) Color.rgb(245, 158, 11) else Color.rgb(37, 99, 235)
        canvas.drawRect(r, selPaint)
        if (locked) {
            textPaint.color = Color.rgb(245, 158, 11)
            textPaint.textSize = 16f
            canvas.drawText("🔒", r.right - 18f, r.top - 4f, textPaint)
        }
    }

    private fun drawImage(im: NoteImageItem, canvas: Canvas, store: NotesStore) {
        val bmp = store.loadImage(im.filename) ?: return
        val r = im.frame()
        canvas.save()
        if (abs(im.rotationDeg) > 0.05f) canvas.rotate(im.rotationDeg, r.centerX(), r.centerY())
        canvas.drawBitmap(bmp, null, r, null)
        canvas.restore()
    }

    private fun drawSticky(stk: NoteSticky, canvas: Canvas) {
        val r = stk.frame()
        canvas.save()
        if (abs(stk.rotationDeg) > 0.05f) canvas.rotate(stk.rotationDeg, r.centerX(), r.centerY())
        bgPaint.color = Color.argb(40, 0, 0, 0)
        canvas.drawRoundRect(RectF(r.left + 4f, r.top + 6f, r.right + 4f, r.bottom + 6f), 12f, 12f, bgPaint)
        bgPaint.color = NoteCodec.parseHexColor(stk.bgHex, Color.rgb(254, 240, 138))
        canvas.drawRoundRect(r, 12f, 12f, bgPaint)
        bgPaint.color = Color.argb(24, 0, 0, 0)
        canvas.drawRect(r.left, r.top, r.right, r.top + 16f, bgPaint)

        textPaint.color = Color.rgb(30, 34, 42)
        textPaint.textSize = 14f
        textPaint.typeface = Typeface.DEFAULT
        drawWrappedText(stk.text, r.left + 12f, r.top + 32f, r.width() - 24f, 19f, canvas, textPaint)
        canvas.restore()
    }

    private fun drawTable(tb: NoteTable, canvas: Canvas) {
        val r = tb.frame()
        val rCnt = max(1, tb.rows)
        val cCnt = max(1, tb.cols)
        val cW = r.width() / cCnt
        val cH = r.height() / rCnt

        bgPaint.color = Color.argb(28, 37, 99, 235)
        canvas.drawRect(r.left, r.top, r.right, r.top + cH, bgPaint)

        linePaint.color = Color.argb(170, 60, 74, 98)
        linePaint.strokeWidth = 1.4f
        canvas.drawRect(r, linePaint)
        for (row in 1 until rCnt) {
            val y = r.top + row * cH
            canvas.drawLine(r.left, y, r.right, y, linePaint)
        }
        for (col in 1 until cCnt) {
            val x = r.left + col * cW
            canvas.drawLine(x, r.top, x, r.bottom, linePaint)
        }

        textPaint.color = Color.rgb(24, 30, 44)
        textPaint.textSize = 13.5f
        for (row in 0 until rCnt) {
            textPaint.typeface = if (row == 0) Typeface.DEFAULT_BOLD else Typeface.DEFAULT
            for (col in 0 until cCnt) {
                val cellText = tb.cells.getOrNull(row)?.getOrNull(col) ?: ""
                if (cellText.isNotEmpty()) {
                    canvas.drawText(cellText.take(24), r.left + col * cW + 8f, r.top + row * cH + 22f, textPaint)
                }
            }
        }
        textPaint.typeface = Typeface.DEFAULT
    }

    private fun drawTextBox(box: NoteTextBox, canvas: Canvas) {
        val r = box.frame()
        canvas.save()
        if (abs(box.rotationDeg) > 0.05f) canvas.rotate(box.rotationDeg, r.centerX(), r.centerY())
        textPaint.color = box.colorInt
        textPaint.textSize = box.fontSize
        textPaint.typeface = Typeface.DEFAULT
        drawWrappedText(box.text, r.left + 4f, r.top + box.fontSize + 4f, r.width() - 8f, box.fontSize * 1.35f, canvas, textPaint)
        canvas.restore()
    }

    private fun drawWrappedText(text: String, startX: Float, startY: Float, maxW: Float, lineH: Float, canvas: Canvas, paint: Paint) {
        var y = startY
        for (para in text.split("\n")) {
            val words = para.split(" ")
            var line = ""
            for (w in words) {
                val cand = if (line.isEmpty()) w else "$line $w"
                if (paint.measureText(cand) > maxW && line.isNotEmpty()) {
                    canvas.drawText(line, startX, y, paint)
                    y += lineH
                    line = w
                } else {
                    line = cand
                }
            }
            canvas.drawText(line, startX, y, paint)
            y += lineH
        }
    }

    private fun drawTemplate(tpl: PaperTemplate, rect: RectF, canvas: Canvas) {
        linePaint.color = tpl.lineColor
        linePaint.strokeWidth = 1f
        when (tpl) {
            PaperTemplate.BLANK -> Unit
            PaperTemplate.RULED, PaperTemplate.WARM_CREAM, PaperTemplate.DARK_BOARD -> {
                var y = 96f
                while (y < rect.height() - 32f) {
                    canvas.drawLine(0f, y, rect.width(), y, linePaint)
                    y += 34f
                }
                linePaint.color = tpl.marginColor
                linePaint.strokeWidth = 1.4f
                canvas.drawLine(84f, 0f, 84f, rect.height(), linePaint)
            }
            PaperTemplate.COLLEGE_RULED -> {
                var y = 80f
                while (y < rect.height() - 28f) {
                    canvas.drawLine(0f, y, rect.width(), y, linePaint)
                    y += 25f
                }
                linePaint.color = tpl.marginColor
                linePaint.strokeWidth = 1.3f
                canvas.drawLine(74f, 0f, 74f, rect.height(), linePaint)
            }
            PaperTemplate.DOT_GRID, PaperTemplate.WHITEBOARD -> {
                val step = if (tpl == PaperTemplate.WHITEBOARD) 36f else 28f
                bgPaint.color = tpl.lineColor
                var y = step
                while (y < rect.height() - 16f) {
                    var x = step
                    while (x < rect.width() - 16f) {
                        canvas.drawCircle(x, y, 1.5f, bgPaint)
                        x += step
                    }
                    y += step
                }
            }
            PaperTemplate.SQUARE_GRID -> {
                val step = 28f
                var x = step
                while (x < rect.width()) { canvas.drawLine(x, 0f, x, rect.height(), linePaint); x += step }
                var y = step
                while (y < rect.height()) { canvas.drawLine(0f, y, rect.width(), y, linePaint); y += step }
            }
            PaperTemplate.CORNELL -> {
                val cueX = 210f; val hdrY = 96f; val sumY = rect.height() - 180f
                var y = hdrY + 32f
                while (y < sumY - 12f) { canvas.drawLine(cueX, y, rect.width() - 24f, y, linePaint); y += 30f }
                var sy = sumY + 34f
                while (sy < rect.height() - 24f) { canvas.drawLine(24f, sy, rect.width() - 24f, sy, linePaint); sy += 30f }
                linePaint.color = tpl.marginColor; linePaint.strokeWidth = 1.6f
                canvas.drawLine(0f, hdrY, rect.width(), hdrY, linePaint)
                canvas.drawLine(cueX, hdrY, cueX, sumY, linePaint)
                canvas.drawLine(0f, sumY, rect.width(), sumY, linePaint)
            }
            PaperTemplate.DAILY_PLANNER -> {
                val hdrY = 86f; val midX = rect.width() * 0.52f
                linePaint.color = tpl.marginColor; linePaint.strokeWidth = 1.6f
                canvas.drawLine(28f, hdrY, rect.width() - 28f, hdrY, linePaint)
                canvas.drawLine(midX, hdrY + 12f, midX, rect.height() - 32f, linePaint)

                textPaint.color = Color.argb(215, 38, 52, 82)
                textPaint.textSize = 22f; textPaint.typeface = Typeface.DEFAULT_BOLD
                canvas.drawText("DAILY PLANNER", 32f, 62f, textPaint)
                textPaint.textSize = 12f
                canvas.drawText("SCHEDULE", 32f, hdrY + 26f, textPaint)
                canvas.drawText("TOP PRIORITIES & NOTES", midX + 20f, hdrY + 26f, textPaint)

                linePaint.color = tpl.lineColor; linePaint.strokeWidth = 1f
                textPaint.typeface = Typeface.MONOSPACE; textPaint.textSize = 11f
                for (i in 0 until 16) {
                    val y = hdrY + 52f + i * 58f
                    if (y >= rect.height() - 36f) break
                    canvas.drawText(String.format("%02d:00", 7 + i), 32f, y + 4f, textPaint)
                    canvas.drawLine(78f, y, midX - 18f, y, linePaint)
                }
                for (i in 0 until 24) {
                    val y = hdrY + 52f + i * 38f
                    if (y >= rect.height() - 36f) break
                    if (i < 8) {
                        canvas.drawRect(midX + 20f, y - 10f, midX + 33f, y + 3f, linePaint)
                        canvas.drawLine(midX + 42f, y + 3f, rect.width() - 28f, y + 3f, linePaint)
                    } else {
                        canvas.drawLine(midX + 20f, y + 3f, rect.width() - 28f, y + 3f, linePaint)
                    }
                }
                textPaint.typeface = Typeface.DEFAULT
            }
        }
    }

    fun drawStroke(stroke: InkStroke, canvas: Canvas, dimmed: Boolean = false) {
        if (stroke.points.isEmpty()) return
        val isChiselHi = stroke.toolKind == "highlighter"
        val isRoundHi = stroke.toolKind == "highlighter_round"
        val isHi = isChiselHi || isRoundHi
        val isFountain = stroke.toolKind == "fountain"
        val isPencil = stroke.toolKind == "pencil"
        val isFeltTip = stroke.toolKind == "felttip"
        val isTape = stroke.toolKind == "tape"
        val alphaScale = if (dimmed) 0.18f else 1.0f

        val p = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            strokeJoin = Paint.Join.ROUND
            strokeCap = when {
                isChiselHi || isTape -> Paint.Cap.SQUARE
                else -> Paint.Cap.ROUND
            }
            color = stroke.colorInt
            alpha = when {
                isTape -> if (stroke.revealed) 46 else 245
                isHi -> (92 * alphaScale).toInt()
                isPencil -> (165 * alphaScale).toInt()
                else -> (255 * alphaScale).toInt()
            }
        }

        if (stroke.points.size == 1) {
            val pt = stroke.points[0]
            p.style = Paint.Style.FILL
            val r = max(1f, stroke.width * (if (isFountain || isPencil) max(0.35f, pt.pressure) else 1f) * 0.5f)
            canvas.drawCircle(pt.x, pt.y, r, p)
            return
        }

        if (isTape) {
            p.strokeWidth = max(18f, stroke.width)
            val path = Path()
            path.moveTo(stroke.points[0].x, stroke.points[0].y)
            for (i in 1 until stroke.points.size) path.lineTo(stroke.points[i].x, stroke.points[i].y)
            canvas.drawPath(path, p)
            // Subtle white dashed stripe along tape center so it looks like masking study tape
            val stripe = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                style = Paint.Style.STROKE
                strokeWidth = 1.6f
                color = if (stroke.revealed) stroke.colorInt else Color.argb(120, 255, 255, 255)
                pathEffect = DashPathEffect(floatArrayOf(8f, 8f), 0f)
            }
            canvas.drawPath(path, stripe)
            return
        }

        if (isFountain || isPencil) {
            var prevMidX = stroke.points[0].x
            var prevMidY = stroke.points[0].y
            val seg = Path()
            if (isPencil) {
                p.pathEffect = DashPathEffect(floatArrayOf(3.2f, 1.1f), 0f)
            }
            for (i in 1 until stroke.points.size) {
                val p0 = stroke.points[i - 1]
                val p1 = stroke.points[i]
                val midX = (p0.x + p1.x) * 0.5f
                val midY = (p0.y + p1.y) * 0.5f
                val avgP = max(0.18f, min(1.0f, (p0.pressure + p1.pressure) * 0.5f))
                if (isPencil) {
                    p.strokeWidth = max(1.1f, stroke.width * (0.65f + 0.55f * avgP))
                    p.alpha = ((95 + 115 * avgP) * alphaScale).toInt().coerceIn(20, 225)
                } else {
                    p.strokeWidth = max(0.8f, stroke.width * (0.32f + 1.15f * avgP))
                }
                seg.reset()
                seg.moveTo(prevMidX, prevMidY)
                seg.quadTo(p0.x, p0.y, midX, midY)
                canvas.drawPath(seg, p)
                prevMidX = midX; prevMidY = midY
            }
        } else {
            p.strokeWidth = if (isFeltTip) stroke.width * 1.18f else stroke.width
            val path = Path()
            path.moveTo(stroke.points[0].x, stroke.points[0].y)
            for (i in 1 until stroke.points.size - 1) {
                val cur = stroke.points[i]
                val nxt = stroke.points[i + 1]
                path.quadTo(cur.x, cur.y, (cur.x + nxt.x) * 0.5f, (cur.y + nxt.y) * 0.5f)
            }
            val last = stroke.points.last()
            path.lineTo(last.x, last.y)
            canvas.drawPath(path, p)
        }
    }

    /// Renders an interactive translucent graduated ruler (Screenshot 4) with tick marks & degree dial.
    fun drawRuler(canvas: Canvas, cx: Float, cy: Float, angleDeg: Float, length: Float, thickness: Float) {
        canvas.save()
        canvas.translate(cx, cy)
        canvas.rotate(angleDeg)

        val halfL = length * 0.5f
        val halfT = thickness * 0.5f
        val rect = RectF(-halfL, -halfT, halfL, halfT)

        val bodyP = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.FILL
            color = Color.argb(205, 245, 247, 250)
        }
        val borderP = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            color = Color.argb(145, 71, 85, 105)
            strokeWidth = 1.6f
        }
        val tickP = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            color = Color.argb(195, 30, 41, 59)
            strokeWidth = 1.4f
        }
        val numP = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.argb(215, 30, 41, 59)
            textSize = 15f
            textAlign = Paint.Align.CENTER
            typeface = Typeface.DEFAULT_BOLD
        }

        canvas.drawRect(rect, bodyP)
        canvas.drawRect(rect, borderP)

        // Graduated ticks along top & bottom edges (1 unit = 96px, 8 subdivisions per unit)
        val subStep = 12f
        val totalSubs = (halfL / subStep).toInt()
        for (i in -totalSubs..totalSubs) {
            val x = i * subStep
            val isMajor = (i % 8 == 0)
            val isHalf = (i % 4 == 0)
            val tickLen = when {
                isMajor -> 22f
                isHalf -> 15f
                else -> 9f
            }
            // Top edge ticks
            canvas.drawLine(x, -halfT, x, -halfT + tickLen, tickP)
            // Bottom edge ticks
            canvas.drawLine(x, halfT, x, halfT - tickLen, tickP)
            if (isMajor && i != 0) {
                val unitLabel = abs(i / 8).toString()
                canvas.drawText(unitLabel, x, -halfT + 38f, numP)
                canvas.save()
                canvas.rotate(180f, x, halfT - 30f)
                canvas.drawText(unitLabel, x, halfT - 25f, numP)
                canvas.restore()
            }
        }

        // Center Angle Dial Ring & Degree Text (e.g. "0°", "45°")
        val dialP = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            color = Color.argb(145, 100, 116, 139)
            strokeWidth = 4f
            pathEffect = DashPathEffect(floatArrayOf(4f, 10f), 0f)
        }
        canvas.drawCircle(0f, 0f, min(halfT * 0.62f, 36f), dialP)
        val normAngle = ((angleDeg % 360f) + 360f) % 360f
        val dispAngle = if (normAngle > 180f) normAngle - 360f else normAngle
        numP.textSize = 18f
        canvas.drawText("${dispAngle.roundToInt()}°", 0f, 6f, numP)

        canvas.restore()
    }

    fun drawShape(sh: NoteShape, canvas: Canvas) {
        val rect = RectF(min(sh.x1, sh.x2), min(sh.y1, sh.y2), max(sh.x1, sh.x2), max(sh.y1, sh.y2))
        canvas.save()
        if (abs(sh.rotationDeg) > 0.05f) canvas.rotate(sh.rotationDeg, rect.centerX(), rect.centerY())

        val strokeP = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            color = sh.colorInt
            strokeWidth = sh.width
            strokeCap = Paint.Cap.ROUND
            strokeJoin = Paint.Join.ROUND
        }
        val fillP = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.FILL
            color = Color.argb(26, Color.red(sh.colorInt), Color.green(sh.colorInt), Color.blue(sh.colorInt))
        }

        when (sh.kind) {
            ShapeKind.LINE -> canvas.drawLine(sh.x1, sh.y1, sh.x2, sh.y2, strokeP)
            ShapeKind.ARROW -> {
                canvas.drawLine(sh.x1, sh.y1, sh.x2, sh.y2, strokeP)
                val angle = atan2((sh.y2 - sh.y1).toDouble(), (sh.x2 - sh.x1).toDouble())
                val len = max(14.0, sh.width * 4.2)
                val spread = Math.PI / 6.5
                canvas.drawLine(
                    (sh.x2 - len * cos(angle - spread)).toFloat(),
                    (sh.y2 - len * sin(angle - spread)).toFloat(),
                    sh.x2, sh.y2, strokeP
                )
                canvas.drawLine(
                    (sh.x2 - len * cos(angle + spread)).toFloat(),
                    (sh.y2 - len * sin(angle + spread)).toFloat(),
                    sh.x2, sh.y2, strokeP
                )
            }
            ShapeKind.RECT -> canvas.drawRect(rect, strokeP)
            ShapeKind.CARD -> {
                canvas.drawRoundRect(rect, 14f, 14f, fillP)
                canvas.drawRoundRect(rect, 14f, 14f, strokeP)
            }
            ShapeKind.DIAMOND -> {
                val path = Path().apply {
                    moveTo(rect.centerX(), rect.top)
                    lineTo(rect.right, rect.centerY())
                    lineTo(rect.centerX(), rect.bottom)
                    lineTo(rect.left, rect.centerY())
                    close()
                }
                canvas.drawPath(path, fillP)
                canvas.drawPath(path, strokeP)
            }
            ShapeKind.CIRCLE -> canvas.drawOval(rect, strokeP)
            ShapeKind.TRIANGLE -> {
                val path = Path().apply {
                    moveTo(rect.centerX(), rect.top)
                    lineTo(rect.right, rect.bottom)
                    lineTo(rect.left, rect.bottom)
                    close()
                }
                canvas.drawPath(path, strokeP)
            }
        }

        if (!sh.label.isNullOrEmpty()) {
            textPaint.color = sh.colorInt
            textPaint.textSize = 14f
            textPaint.typeface = Typeface.DEFAULT_BOLD
            textPaint.textAlign = Paint.Align.CENTER
            canvas.drawText(sh.label!!, rect.centerX(), rect.centerY() + 5f, textPaint)
            textPaint.textAlign = Paint.Align.LEFT
            textPaint.typeface = Typeface.DEFAULT
        }
        canvas.restore()
    }

    fun exportPdf(notebook: Notebook, store: NotesStore, mode: PdfExportMode, out: OutputStream): Boolean {
        val doc = PdfDocument()
        return try {
            notebook.pages.forEachIndexed { idx, pg ->
                val info = PdfDocument.PageInfo.Builder(pg.width.toInt(), pg.height.toInt(), idx + 1).create()
                val pdfPage = doc.startPage(info)
                if (mode == PdfExportMode.FLATTENED) {
                    val bmp = renderOffscreenCache(pg, 2.0f, store, SelectionState())
                    if (bmp != null) {
                        pdfPage.canvas.drawBitmap(bmp, null, RectF(0f, 0f, pg.width, pg.height), null)
                    } else {
                        drawPage(pg, pdfPage.canvas, store)
                    }
                } else {
                    drawPage(pg, pdfPage.canvas, store)
                }
                doc.finishPage(pdfPage)
            }
            doc.writeTo(out)
            true
        } catch (_: Throwable) {
            false
        } finally {
            doc.close()
        }
    }
}
