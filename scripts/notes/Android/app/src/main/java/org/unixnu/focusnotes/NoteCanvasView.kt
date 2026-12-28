// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 (Android Tablet) — 120Hz+ Focus Pen / Stylus Canvas with:
// • 4x Lighter CPU Offscreen Backing Cache & Hardware Palm Rejection
// • 4 Pen Tips (Ballpoint, Fountain, Fineliner, Pencil), Chisel & Round Highlighters, Study Tape
// • Hold to Convert to Shape (Line / Circle / Rect / Triangle), Draw Straight Lines Highlighter, Scribble to Erase
// • Precision Eraser (S/M/L/AUTO, Erase Entire Stroke vs Partial Segment Trim, Auto Select Previous Tool, Selective Filters)
// • Interactive Translucent Ruler with Drag, 2-Finger Rotate (0°/45°/90° snap) & Edge Drawing Snap
// • Object Snapping, Lock, Rotation, Quick Diagramming, Tables, Sticky Notes & Fading Red Laser.

package org.unixnu.focusnotes

import android.content.Context
import android.graphics.*
import android.os.Handler
import android.os.Looper
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import java.util.UUID
import kotlin.math.*

class NoteCanvasView(context: Context, private val store: NotesStore) : View(context) {
    var page: NotePage = NotePage.blank()
        set(value) {
            field = value
            sel.clear()
            invalidateCache()
            fitPageToViewIfNeeded()
            invalidate()
        }

    var activeLayerID: String? = null
    var previousNonEraserTool: DrawingTool = DrawingTool.PEN
    var activeTool: DrawingTool = DrawingTool.PEN
        set(value) {
            if (field != DrawingTool.ERASER && value == DrawingTool.ERASER) {
                previousNonEraserTool = field
            }
            field = value
            if (value != DrawingTool.LASSO) { sel.clear(); invalidateCache() }
            invalidate()
        }

    // Pen, Highlighter, Tape & Eraser Precision Settings (Screenshots 1–4)
    var activePenTip: PenTip = PenTip.FOUNTAIN
    var activeHighlighterTip: HighlighterTip = HighlighterTip.ROUND
    var holdToConvertToShape: Boolean = true
    var scribbleToErase: Boolean = true
    var highlighterStraightLines: Boolean = true

    var eraserSize: EraserSize = EraserSize.AUTO
    var eraseEntireStroke: Boolean = true
    var autoSelectPreviousTool: Boolean = false
    var eraserFilter: EraserFilter = EraserFilter.ALL

    // Interactive Translucent Ruler (Screenshot 4)
    var rulerVisible: Boolean = false
        set(value) {
            field = value
            if (value && rulerCenterX <= 0f) {
                rulerCenterX = page.width * 0.5f
                rulerCenterY = page.height * 0.45f
            }
            invalidate()
        }
    var rulerCenterX: Float = 397f
    var rulerCenterY: Float = 520f
    var rulerAngleDeg: Float = 0f
    private val rulerLength: Float = 960f
    private val rulerThickness: Float = 104f
    private var draggingRuler = false
    private var lastRulerTouch = PointF()
    private var lastTwoFingerAngle: Float? = null

    var activeShapeKind: ShapeKind = ShapeKind.CARD
    var activeColor: Int = Color.rgb(24, 30, 44)
    var activeHighlighterColor: Int = Color.rgb(163, 230, 53) // Lime Green like Screenshot 3
    var activeTapeColor: Int = Color.rgb(245, 158, 11)
    var activeStickyHex: String = "#FEF08A"
    var strokeWidth: Float = 3.2f
    var highlighterWidth: Float = 20f
    var palmRejectionEnabled: Boolean = false
    var snappingEnabled: Boolean = true
    var readingMode: Boolean = false
        set(value) {
            field = value
            if (value) { sel.clear(); invalidateCache() }
            invalidate()
        }
    var audioReplayTime: Double? = null
        set(value) {
            field = value
            invalidateCache()
            invalidate()
        }
    var currentRecordingOffsetProvider: (() -> Double?)? = null

    var onPageMutated: ((NotePage, Boolean) -> Unit)? = null
    var onStatus: ((String) -> Unit)? = null
    var onAutoSwitchTool: ((DrawingTool) -> Unit)? = null
    var onRequestEditText: ((title: String, initial: String, onSave: (String) -> Unit) -> Unit)? = null

    var zoomScale: Float = 1.0f
        private set
    private var panX: Float = 24f
    private var panY: Float = 24f
    private var hasInitializedViewport = false

    private var cachedBitmap: Bitmap? = null
    private var cacheDirty = true

    private var activeStroke: InkStroke? = null
    private var activeShape: NoteShape? = null
    private var convertedByHold = false
    private var rulerSnapEdgeSign: Float = 0f // -1 top edge, +1 bottom edge, 0 free
    private val lassoPathPoints = mutableListOf<PointF>()
    private val sel = SelectionState()
    private var draggingSelection = false
    private var lastDragPt = PointF()
    private var snapGuideX: Float? = null
    private var snapGuideY: Float? = null
    private var tempEraser = false

    private var isPanning = false
    private var lastPanFocusX = 0f
    private var lastPanFocusY = 0f

    private val laserPoints = mutableListOf<Pair<PointF, Long>>()
    private val handler = Handler(Looper.getMainLooper())
    private val laserTicker = object : Runnable {
        override fun run() {
            val now = System.currentTimeMillis()
            laserPoints.removeAll { (now - it.second) > 1100L }
            invalidate()
            if (laserPoints.isNotEmpty()) handler.postDelayed(this, 35)
        }
    }

    // Hold-to-Convert-to-Shape stillness timer (450ms)
    private val holdShapeRunnable = Runnable {
        tryConvertActiveStrokeToShape()
    }

    private val bgCanvasPaint = Paint().apply { color = Color.rgb(30, 36, 48) }
    private val shadowPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.argb(65, 0, 0, 0) }
    private val guidePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.rgb(56, 189, 248)
        strokeWidth = 1.6f
        style = Paint.Style.STROKE
        pathEffect = DashPathEffect(floatArrayOf(6f, 6f), 0f)
    }
    private val lassoStrokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.rgb(37, 99, 235)
        strokeWidth = 2f
        style = Paint.Style.STROKE
        pathEffect = DashPathEffect(floatArrayOf(8f, 5f), 0f)
    }
    private val lassoFillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.argb(28, 37, 99, 235)
        style = Paint.Style.FILL
    }
    private val laserPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
    }

    private val scaleDetector = ScaleGestureDetector(context, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
        override fun onScale(detector: ScaleGestureDetector): Boolean {
            if (draggingRuler) return false
            val oldScale = zoomScale
            val next = max(0.35f, min(3.5f, zoomScale * detector.scaleFactor))
            val fx = detector.focusX; val fy = detector.focusY
            panX = fx - (fx - panX) * (next / oldScale)
            panY = fy - (fy - panY) * (next / oldScale)
            zoomScale = next
            invalidateCache(); invalidate()
            return true
        }
    })

    fun invalidateCache() { cacheDirty = true }

    fun setZoom(scale: Float) {
        zoomScale = max(0.35f, min(3.5f, scale))
        centerPageInView(); invalidateCache(); invalidate()
    }

    fun rotateRuler(deltaDeg: Float) {
        rulerAngleDeg = (rulerAngleDeg + deltaDeg) % 360f
        invalidate()
    }

    fun resetRuler() {
        rulerCenterX = page.width * 0.5f
        rulerCenterY = page.height * 0.45f
        rulerAngleDeg = 0f
        invalidate()
    }

    fun clearPageUnlocked() {
        page.strokes.removeAll { !it.locked }
        page.shapes.removeAll { !it.locked }
        page.textBoxes.removeAll { !it.locked }
        page.stickies.removeAll { !it.locked }
        page.tables.removeAll { !it.locked }
        page.images.removeAll { !it.locked }
        sel.clear()
        invalidateCache(); invalidate()
        onPageMutated?.invoke(page, true)
        onStatus?.invoke("Cleared unlocked content on current page")
    }

    fun fitPageToViewIfNeeded() {
        if (width <= 0 || height <= 0) return
        val marginX = 24f
        val marginY = 24f
        val fitScale = min((width - marginX * 2f) / page.width, (height - marginY * 2f) / page.height)
        zoomScale = max(0.25f, min(1.8f, fitScale))
        centerPageInView()
        invalidateCache()
        hasInitializedViewport = true
    }

    private fun centerPageInView() {
        panX = (width - page.width * zoomScale) * 0.5f
        panY = max(16f, (height - page.height * zoomScale) * 0.5f)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        if (w > 0 && h > 0 && (!hasInitializedViewport || abs(w - oldw) > 40)) {
            fitPageToViewIfNeeded()
        }
    }

    private fun screenToPage(sx: Float, sy: Float): PointF =
        PointF((sx - panX) / zoomScale, (sy - panY) / zoomScale)

    // Ruler coordinate math (transform page point into ruler's local frame)
    private fun pageToRulerLocal(pt: PointF): PointF {
        val dx = pt.x - rulerCenterX
        val dy = pt.y - rulerCenterY
        val rad = -rulerAngleDeg * PI / 180.0
        val c = cos(rad).toFloat(); val s = sin(rad).toFloat()
        return PointF(dx * c - dy * s, dx * s + dy * c)
    }

    private fun rulerLocalToPage(lx: Float, ly: Float): PointF {
        val rad = rulerAngleDeg * PI / 180.0
        val c = cos(rad).toFloat(); val s = sin(rad).toFloat()
        return PointF(rulerCenterX + lx * c - ly * s, rulerCenterY + lx * s + ly * c)
    }

    private fun isInsideRulerBody(pt: PointF): Boolean {
        if (!rulerVisible) return false
        val l = pageToRulerLocal(pt)
        return abs(l.x) <= rulerLength * 0.5f && abs(l.y) <= rulerThickness * 0.44f
    }

    private fun detectRulerEdgeSnap(pt: PointF): Float {
        if (!rulerVisible) return 0f
        val l = pageToRulerLocal(pt)
        if (abs(l.x) > rulerLength * 0.52f) return 0f
        val halfT = rulerThickness * 0.5f
        if (abs(l.y - (-halfT)) <= 24f) return -1f
        if (abs(l.y - halfT) <= 24f) return 1f
        return 0f
    }

    private fun snapPointToRulerEdge(pt: PointF, edgeSign: Float): PointF {
        if (edgeSign == 0f || !rulerVisible) return pt
        val l = pageToRulerLocal(pt)
        val edgeY = edgeSign * (rulerThickness * 0.5f + 2f)
        return rulerLocalToPage(l.x, edgeY)
    }

    // MARK: - Selection & Smart Pro Actions

    fun hasSelection(): Boolean = !sel.isEmpty()

    fun deleteSelection() {
        if (sel.isEmpty()) { onStatus?.invoke("Use Lasso to select items first"); return }
        page.strokes.removeAll { sel.strokeIDs.contains(it.id) && !it.locked }
        page.shapes.removeAll { sel.shapeIDs.contains(it.id) && !it.locked }
        page.textBoxes.removeAll { sel.textIDs.contains(it.id) && !it.locked }
        page.stickies.removeAll { sel.stickyIDs.contains(it.id) && !it.locked }
        page.tables.removeAll { sel.tableIDs.contains(it.id) && !it.locked }
        page.images.removeAll { sel.imageIDs.contains(it.id) && !it.locked }
        sel.clear(); invalidateCache(); invalidate()
        onPageMutated?.invoke(page, true)
        onStatus?.invoke("Deleted unlocked selected item(s)")
    }

    fun toggleLockSelection() {
        if (sel.isEmpty()) { onStatus?.invoke("Select items with Lasso first to Lock / Unlock"); return }
        var anyUnlocked = false
        page.strokes.filter { sel.strokeIDs.contains(it.id) }.forEach { if (!it.locked) anyUnlocked = true }
        page.shapes.filter { sel.shapeIDs.contains(it.id) }.forEach { if (!it.locked) anyUnlocked = true }
        page.textBoxes.filter { sel.textIDs.contains(it.id) }.forEach { if (!it.locked) anyUnlocked = true }
        page.stickies.filter { sel.stickyIDs.contains(it.id) }.forEach { if (!it.locked) anyUnlocked = true }
        page.tables.filter { sel.tableIDs.contains(it.id) }.forEach { if (!it.locked) anyUnlocked = true }
        page.images.filter { sel.imageIDs.contains(it.id) }.forEach { if (!it.locked) anyUnlocked = true }
        val target = anyUnlocked
        page.strokes.filter { sel.strokeIDs.contains(it.id) }.forEach { it.locked = target }
        page.shapes.filter { sel.shapeIDs.contains(it.id) }.forEach { it.locked = target }
        page.textBoxes.filter { sel.textIDs.contains(it.id) }.forEach { it.locked = target }
        page.stickies.filter { sel.stickyIDs.contains(it.id) }.forEach { it.locked = target }
        page.tables.filter { sel.tableIDs.contains(it.id) }.forEach { it.locked = target }
        page.images.filter { sel.imageIDs.contains(it.id) }.forEach { it.locked = target }
        invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
        onStatus?.invoke(if (target) "🔒 Locked selected object(s)" else "🔓 Unlocked selected object(s)")
    }

    fun rotateSelection(degrees: Float) {
        if (sel.isEmpty()) { onStatus?.invoke("Select a shape, sticky, text, or image first to rotate"); return }
        page.shapes.filter { sel.shapeIDs.contains(it.id) && !it.locked }.forEach { it.rotationDeg = (it.rotationDeg + degrees) % 360f }
        page.textBoxes.filter { sel.textIDs.contains(it.id) && !it.locked }.forEach { it.rotationDeg = (it.rotationDeg + degrees) % 360f }
        page.stickies.filter { sel.stickyIDs.contains(it.id) && !it.locked }.forEach { it.rotationDeg = (it.rotationDeg + degrees) % 360f }
        page.images.filter { sel.imageIDs.contains(it.id) && !it.locked }.forEach { it.rotationDeg = (it.rotationDeg + degrees) % 360f }
        invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
    }

    fun recolorSelection(colorInt: Int) {
        if (sel.isEmpty()) return
        page.strokes.filter { sel.strokeIDs.contains(it.id) && !it.locked }.forEach { it.colorInt = colorInt }
        page.shapes.filter { sel.shapeIDs.contains(it.id) && !it.locked }.forEach { it.colorInt = colorInt }
        page.textBoxes.filter { sel.textIDs.contains(it.id) && !it.locked }.forEach { it.colorInt = colorInt }
        val hex = NoteCodec.toHex(colorInt)
        page.stickies.filter { sel.stickyIDs.contains(it.id) && !it.locked }.forEach { it.bgHex = hex }
        invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
    }

    fun smartStraightenSelection() {
        val targets = page.strokes.filter { sel.strokeIDs.contains(it.id) && !it.locked }
        if (targets.isEmpty()) { onStatus?.invoke("Lasso handwritten strokes first, then tap ✨"); return }
        val neat = SmartEngine.straightenStrokes(targets).associateBy { it.id }
        for (i in page.strokes.indices) neat[page.strokes[i].id]?.let { page.strokes[i] = it }
        invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
        onStatus?.invoke("✨ Straightened & smoothed ${targets.size} stroke(s)")
    }

    fun addConnectedDiagramNode() {
        val src = page.shapes.firstOrNull { sel.shapeIDs.contains(it.id) }
            ?: page.shapes.lastOrNull { it.kind != ShapeKind.ARROW && it.kind != ShapeKind.LINE }
        if (src == null) { onStatus?.invoke("Draw or select a Diagram shape first, then tap +Conn"); return }
        val bb = src.boundingBox()
        val w = max(110f, bb.width() - 16f); val h = max(52f, bb.height() - 16f); val gap = 52f
        val nx = min(page.width - w - 24f, bb.right + gap); val ny = bb.top + 8f
        val lid = activeLayerID ?: page.ensureLayers()
        page.shapes.add(NoteShape(layerID = lid, kind = ShapeKind.ARROW, colorInt = src.colorInt, width = max(2.2f, src.width), x1 = bb.right - 6f, y1 = bb.centerY(), x2 = nx - 4f, y2 = ny + h * 0.5f))
        val node = NoteShape(layerID = lid, kind = if (src.kind == ShapeKind.ARROW) ShapeKind.CARD else src.kind, colorInt = src.colorInt, width = src.width, x1 = nx, y1 = ny, x2 = nx + w, y2 = ny + h, label = "Step ${page.shapes.size + 1}")
        page.shapes.add(node)
        sel.clear(); sel.shapeIDs.add(node.id)
        invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
        onStatus?.invoke("Added connected diagram node")
    }

    fun insertTable(rows: Int = 3, cols: Int = 3) {
        val lid = activeLayerID ?: page.ensureLayers()
        val cells = MutableList(rows) { r -> MutableList(cols) { c -> if (r == 0) "Col ${c + 1}" else "" } }
        val tb = NoteTable(layerID = lid, rows = rows, cols = cols, cells = cells, x = 84f, y = 140f, width = min(560f, page.width - 160f), height = rows * 44f)
        page.tables.add(tb)
        activeTool = DrawingTool.LASSO
        sel.clear(); sel.tableIDs.add(tb.id)
        invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
        onStatus?.invoke("Inserted ${rows}×${cols} table — tap cell with Lasso to edit")
    }

    fun insertImage(filename: String, bmp: Bitmap) {
        val ratio = if (bmp.width > 0) bmp.height.toFloat() / bmp.width.toFloat() else 0.75f
        val w = min(page.width * 0.52f, max(180f, bmp.width.toFloat()))
        val h = min(page.height * 0.50f, w * ratio)
        val lid = activeLayerID ?: page.ensureLayers()
        val item = NoteImageItem(layerID = lid, filename = filename, x = (page.width - w) * 0.5f, y = (page.height - h) * 0.35f, width = w, height = h)
        page.images.add(item)
        activeTool = DrawingTool.LASSO
        sel.clear(); sel.imageIDs.add(item.id)
        invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
        onStatus?.invoke("Image inserted — drag, rotate, or lock with Lasso")
    }

    // MARK: - Hold-to-Convert-to-Shape & Scribble-to-Erase Intelligence

    private fun tryConvertActiveStrokeToShape() {
        if (!holdToConvertToShape) return
        val st = activeStroke ?: return
        if (st.points.size < 6) return
        val pts = st.points
        val first = pts.first(); val last = pts.last()
        val bb = st.boundingBox()
        val diag = hypot(bb.width().toDouble(), bb.height().toDouble()).toFloat()
        if (diag < 28f) return

        val startEndDist = hypot((last.x - first.x).toDouble(), (last.y - first.y).toDouble()).toFloat()

        // Highlighter straight line or Pen straight line
        val isHighlighter = st.toolKind.startsWith("highlighter")
        if (startEndDist > diag * 0.72f || isHighlighter) {
            // Check average perpendicular deviation from chord first->last
            val dx = last.x - first.x; val dy = last.y - first.y
            val len = max(1f, hypot(dx.toDouble(), dy.toDouble()).toFloat())
            var maxDev = 0f
            for (p in pts) {
                val dev = abs((p.x - first.x) * dy - (p.y - first.y) * dx) / len
                if (dev > maxDev) maxDev = dev
            }
            if (maxDev < max(26f, len * 0.18f) || isHighlighter) {
                if (isHighlighter) {
                    // Keep as crisp 2-point straight highlighter bar
                    val straightY = if (abs(dy) < len * 0.12f) first.y else last.y
                    st.points.clear()
                    st.points.add(InkPoint(first.x, first.y, first.pressure))
                    st.points.add(InkPoint(last.x, straightY, last.pressure))
                    convertedByHold = true
                    invalidate()
                    onStatus?.invoke("✨ Snapped highlighter to straight line")
                } else {
                    val endY = if (abs(dy) < len * 0.08f) first.y else last.y
                    val endX = if (abs(dx) < len * 0.08f) first.x else last.x
                    activeShape = NoteShape(
                        layerID = st.layerID, kind = ShapeKind.LINE, colorInt = st.colorInt,
                        width = st.width, x1 = first.x, y1 = first.y, x2 = endX, y2 = endY
                    )
                    activeStroke = null
                    convertedByHold = true
                    invalidate()
                    onStatus?.invoke("✨ Hold-to-Shape: snapped to Straight Line")
                }
                return
            }
        }

        // Closed loop -> Circle vs Triangle vs Rectangle
        if (startEndDist < max(48f, diag * 0.34f)) {
            val cx = bb.centerX(); val cy = bb.centerY()
            val rx = max(12f, bb.width() * 0.5f); val ry = max(12f, bb.height() * 0.5f)
            var ellipseErr = 0.0
            for (p in pts) {
                val nx = (p.x - cx) / rx; val ny = (p.y - cy) / ry
                ellipseErr += abs(sqrt((nx * nx + ny * ny).toDouble()) - 1.0)
            }
            ellipseErr /= pts.size

            // Count points near top center vs bottom corners to detect Triangle
            val topMidHits = pts.count { abs(it.x - cx) < rx * 0.35f && it.y < bb.top + ry * 0.45f }
            val topCornerHits = pts.count { abs(it.x - cx) > rx * 0.55f && it.y < bb.top + ry * 0.45f }

            val kind = when {
                ellipseErr < 0.22 -> ShapeKind.CIRCLE
                topMidHits > 0 && topCornerHits == 0 -> ShapeKind.TRIANGLE
                else -> ShapeKind.RECT
            }
            activeShape = NoteShape(
                layerID = st.layerID, kind = kind, colorInt = st.colorInt,
                width = st.width, x1 = bb.left + 6f, y1 = bb.top + 6f, x2 = bb.right - 6f, y2 = bb.bottom - 6f
            )
            activeStroke = null
            convertedByHold = true
            invalidate()
            onStatus?.invoke("✨ Hold-to-Shape: converted to ${kind.label}")
        }
    }

    private fun isScribbleGesture(st: InkStroke): Boolean {
        if (!scribbleToErase || st.points.size < 16) return false
        if (st.toolKind.startsWith("highlighter") || st.toolKind == "tape") return false
        var xReversals = 0; var yReversals = 0
        var lastDirX = 0; var lastDirY = 0
        var totalLen = 0.0
        for (i in 1 until st.points.size) {
            val dx = st.points[i].x - st.points[i - 1].x
            val dy = st.points[i].y - st.points[i - 1].y
            totalLen += hypot(dx.toDouble(), dy.toDouble())
            if (abs(dx) > 3.5f) {
                val d = if (dx > 0) 1 else -1
                if (lastDirX != 0 && d != lastDirX) xReversals++
                lastDirX = d
            }
            if (abs(dy) > 3.5f) {
                val d = if (dy > 0) 1 else -1
                if (lastDirY != 0 && d != lastDirY) yReversals++
                lastDirY = d
            }
        }
        val bb = st.boundingBox()
        val diag = max(20.0, hypot(bb.width().toDouble(), bb.height().toDouble()))
        return (xReversals >= 4 || yReversals >= 4) && totalLen > diag * 3.0
    }

    // MARK: - Touch & Hardware Stylus Handling

    override fun onTouchEvent(event: MotionEvent): Boolean {
        // Two-finger Ruler rotation when touching on/near ruler
        if (event.pointerCount >= 2 && rulerVisible) {
            val mid = screenToPage((event.getX(0) + event.getX(1)) * 0.5f, (event.getY(0) + event.getY(1)) * 0.5f)
            val a = Math.toDegrees(atan2((event.getY(1) - event.getY(0)).toDouble(), (event.getX(1) - event.getX(0)).toDouble())).toFloat()
            if (draggingRuler || isInsideRulerBody(mid)) {
                handler.removeCallbacks(holdShapeRunnable)
                activeStroke = null; activeShape = null
                when (event.actionMasked) {
                    MotionEvent.ACTION_POINTER_DOWN -> {
                        draggingRuler = true; lastTwoFingerAngle = a; lastRulerTouch = mid
                    }
                    MotionEvent.ACTION_MOVE -> {
                        lastTwoFingerAngle?.let { prev ->
                            var delta = a - prev
                            if (delta > 180f) delta -= 360f
                            if (delta < -180f) delta += 360f
                            var nextAngle = (rulerAngleDeg + delta) % 360f
                            // Gentle magnetic snap to 0°, ±45°, ±90°
                            for (snap in listOf(0f, 45f, -45f, 90f, -90f, 180f, -180f)) {
                                if (abs(nextAngle - snap) < 2.2f) { nextAngle = snap; break }
                            }
                            rulerAngleDeg = nextAngle
                        }
                        rulerCenterX += mid.x - lastRulerTouch.x
                        rulerCenterY += mid.y - lastRulerTouch.y
                        lastTwoFingerAngle = a; lastRulerTouch = mid
                        invalidate()
                    }
                    MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        draggingRuler = false; lastTwoFingerAngle = null
                    }
                }
                return true
            }
        }

        scaleDetector.onTouchEvent(event)

        // Two-finger pan & pinch zoom always works (even with Palm Rejection ON!)
        if (event.pointerCount >= 2) {
            handler.removeCallbacks(holdShapeRunnable)
            activeStroke = null; activeShape = null; tempEraser = false
            val fx = (event.getX(0) + event.getX(1)) * 0.5f
            val fy = (event.getY(0) + event.getY(1)) * 0.5f
            when (event.actionMasked) {
                MotionEvent.ACTION_POINTER_DOWN -> { isPanning = true; lastPanFocusX = fx; lastPanFocusY = fy }
                MotionEvent.ACTION_MOVE -> if (isPanning) {
                    panX += fx - lastPanFocusX; panY += fy - lastPanFocusY
                    lastPanFocusX = fx; lastPanFocusY = fy; invalidate()
                }
                MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> isPanning = false
            }
            return true
        }
        if (isPanning) {
            if (event.actionMasked == MotionEvent.ACTION_UP || event.actionMasked == MotionEvent.ACTION_CANCEL) isPanning = false
            return true
        }

        val toolType = event.getToolType(0)
        val isStylus = (toolType == MotionEvent.TOOL_TYPE_STYLUS || toolType == MotionEvent.TOOL_TYPE_ERASER)
        val rawPt = screenToPage(event.x, event.y)

        // Single-finger drag inside Ruler body moves the ruler smoothly
        if (draggingRuler) {
            when (event.actionMasked) {
                MotionEvent.ACTION_MOVE -> {
                    rulerCenterX += rawPt.x - lastRulerTouch.x
                    rulerCenterY += rawPt.y - lastRulerTouch.y
                    lastRulerTouch = rawPt
                    invalidate()
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> draggingRuler = false
            }
            return true
        }
        if (event.actionMasked == MotionEvent.ACTION_DOWN && isInsideRulerBody(rawPt)) {
            draggingRuler = true; lastRulerTouch = rawPt
            return true
        }

        // Reading Mode: tap Study Tape to reveal/hide answer; drag finger to pan page smoothly!
        if (readingMode && activeTool != DrawingTool.HIGHLIGHTER && activeTool != DrawingTool.LASER) {
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    lastPanFocusX = event.x; lastPanFocusY = event.y
                    val tappedTape = page.strokes.lastOrNull { it.toolKind == "tape" && it.boundingBox().insetSafe(-10f).contains(rawPt.x, rawPt.y) }
                    if (tappedTape != null) {
                        tappedTape.revealed = !tappedTape.revealed
                        invalidateCache(); invalidate()
                        onPageMutated?.invoke(page, false)
                        onStatus?.invoke(if (tappedTape.revealed) "🩹 Study Tape revealed — tap again to hide" else "🩹 Study Tape hidden")
                        return true
                    }
                }
                MotionEvent.ACTION_MOVE -> {
                    panX += event.x - lastPanFocusX; panY += event.y - lastPanFocusY
                    lastPanFocusX = event.x; lastPanFocusY = event.y; invalidate()
                }
            }
            return true
        }

        if (palmRejectionEnabled && !isStylus) return true

        val pressure = if (event.pressure > 0.01f) min(1f, event.pressure) else 0.62f
        val lid = activeLayerID ?: page.ensureLayers()
        val stylusEraserPressed = toolType == MotionEvent.TOOL_TYPE_ERASER ||
            (event.buttonState and (MotionEvent.BUTTON_STYLUS_PRIMARY or MotionEvent.BUTTON_STYLUS_SECONDARY)) != 0

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                convertedByHold = false
                if (page.isLayerLocked(lid) && activeTool != DrawingTool.LASSO && activeTool != DrawingTool.LASER) {
                    onStatus?.invoke("Active layer is locked — unlock in Layers")
                    return true
                }
                if (stylusEraserPressed) { tempEraser = true; eraseAt(rawPt); return true }

                when (activeTool) {
                    DrawingTool.PEN, DrawingTool.HIGHLIGHTER, DrawingTool.TAPE -> {
                        // In Tape mode, tapping an existing tape toggles peek/reveal
                        if (activeTool == DrawingTool.TAPE) {
                            val existing = page.strokes.lastOrNull { it.toolKind == "tape" && it.boundingBox().contains(rawPt.x, rawPt.y) }
                            if (existing != null) {
                                existing.revealed = !existing.revealed
                                invalidateCache(); invalidate(); onPageMutated?.invoke(page, false)
                                onStatus?.invoke(if (existing.revealed) "🩹 Study Tape peeked" else "🩹 Study Tape masked")
                                return true
                            }
                        }
                        rulerSnapEdgeSign = detectRulerEdgeSnap(rawPt)
                        val pt = snapPointToRulerEdge(rawPt, rulerSnapEdgeSign)
                        val kind = when (activeTool) {
                            DrawingTool.PEN -> activePenTip.toolKind
                            DrawingTool.HIGHLIGHTER -> if (activeHighlighterTip == HighlighterTip.ROUND) "highlighter_round" else "highlighter"
                            else -> "tape"
                        }
                        val col = when (activeTool) {
                            DrawingTool.HIGHLIGHTER -> activeHighlighterColor
                            DrawingTool.TAPE -> activeTapeColor
                            else -> activeColor
                        }
                        val w = when (activeTool) {
                            DrawingTool.HIGHLIGHTER -> highlighterWidth
                            DrawingTool.TAPE -> max(22f, highlighterWidth)
                            else -> strokeWidth
                        }
                        activeStroke = InkStroke(
                            layerID = lid, toolKind = kind, colorInt = col, width = w,
                            points = mutableListOf(InkPoint(pt.x, pt.y, pressure)),
                            audioOffsetSec = currentRecordingOffsetProvider?.invoke()
                        )
                        invalidate()
                    }
                    DrawingTool.SHAPE -> {
                        activeShape = NoteShape(layerID = lid, kind = activeShapeKind, colorInt = activeColor, width = strokeWidth, x1 = rawPt.x, y1 = rawPt.y, x2 = rawPt.x, y2 = rawPt.y)
                        invalidate()
                    }
                    DrawingTool.ERASER -> eraseAt(rawPt)
                    DrawingTool.LASSO -> handleLassoDown(rawPt)
                    DrawingTool.TEXT_BOX -> handleTextBoxTap(rawPt, lid)
                    DrawingTool.STICKY -> handleStickyTap(rawPt, lid)
                    DrawingTool.LASER -> addLaser(rawPt)
                }
            }

            MotionEvent.ACTION_MOVE -> {
                if (tempEraser) { eraseAt(rawPt); return true }
                when (activeTool) {
                    DrawingTool.PEN, DrawingTool.HIGHLIGHTER, DrawingTool.TAPE -> {
                        if (convertedByHold) {
                            // Allow live resizing of Hold-converted line/shape while pen is still held down!
                            activeShape?.let { it.x2 = rawPt.x; it.y2 = rawPt.y; invalidate() }
                            return true
                        }
                        val st = activeStroke ?: return true
                        val pt = snapPointToRulerEdge(rawPt, rulerSnapEdgeSign)

                        // Straight-line Highlighter OR Study Tape auto-straighten
                        if ((activeTool == DrawingTool.HIGHLIGHTER && highlighterStraightLines) || activeTool == DrawingTool.TAPE || rulerSnapEdgeSign != 0f) {
                            val start = st.points.first()
                            val dy = pt.y - start.y
                            val dx = pt.x - start.x
                            val len = hypot(dx.toDouble(), dy.toDouble()).toFloat()
                            val snappedY = if (rulerSnapEdgeSign == 0f && abs(dy) < max(16f, len * 0.14f)) start.y else pt.y
                            if (st.points.size == 1) st.points.add(InkPoint(pt.x, snappedY, pressure))
                            else { st.points[1].x = pt.x; st.points[1].y = snappedY }
                            invalidate()
                            return true
                        }

                        var movedEnough = false
                        for (h in 0 until event.historySize) {
                            val hp = screenToPage(event.getHistoricalX(0, h), event.getHistoricalY(0, h))
                            val hPres = max(0.05f, min(1f, event.getHistoricalPressure(0, h)))
                            val last = st.points.last()
                            if (hypot((hp.x - last.x).toDouble(), (hp.y - last.y).toDouble()) >= 1.1) {
                                st.points.add(InkPoint(hp.x, hp.y, hPres))
                                movedEnough = true
                            }
                        }
                        val last = st.points.last()
                        val dist = hypot((pt.x - last.x).toDouble(), (pt.y - last.y).toDouble())
                        if (dist >= 1.1) {
                            st.points.add(InkPoint(pt.x, pt.y, pressure))
                            if (dist >= 3.0) movedEnough = true
                        }
                        // Reset Hold-to-Convert-to-Shape 450ms stillness timer whenever stylus moves
                        if (holdToConvertToShape) {
                            if (movedEnough) {
                                handler.removeCallbacks(holdShapeRunnable)
                                handler.postDelayed(holdShapeRunnable, 450)
                            }
                        }
                        invalidate()
                    }
                    DrawingTool.SHAPE -> activeShape?.let { it.x2 = rawPt.x; it.y2 = rawPt.y; invalidate() }
                    DrawingTool.ERASER -> eraseAt(rawPt)
                    DrawingTool.LASSO -> handleLassoMove(rawPt)
                    DrawingTool.LASER -> addLaser(rawPt)
                    else -> Unit
                }
            }

            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                handler.removeCallbacks(holdShapeRunnable)
                rulerSnapEdgeSign = 0f
                if (tempEraser) {
                    tempEraser = false; invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
                    return true
                }
                when (activeTool) {
                    DrawingTool.PEN, DrawingTool.HIGHLIGHTER, DrawingTool.TAPE -> {
                        if (activeShape != null && convertedByHold) {
                            page.shapes.add(activeShape!!)
                            activeShape = null; convertedByHold = false
                            invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
                            return true
                        }
                        activeStroke?.let { st ->
                            activeStroke = null
                            // Scribble-to-Erase gesture check!
                            if (activeTool == DrawingTool.PEN && isScribbleGesture(st)) {
                                val box = st.boundingBox()
                                val beforeS = page.strokes.size; val beforeSh = page.shapes.size
                                page.strokes.removeAll { !it.locked && RectF.intersects(box, it.boundingBox()) }
                                page.shapes.removeAll { !it.locked && RectF.intersects(box, it.boundingBox()) }
                                invalidateCache(); invalidate()
                                if (page.strokes.size != beforeS || page.shapes.size != beforeSh) {
                                    onPageMutated?.invoke(page, true)
                                    onStatus?.invoke("✨ Scribble-to-Erase removed items under scribble")
                                }
                                return true
                            }
                            page.strokes.add(st)
                            invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
                        }
                    }
                    DrawingTool.SHAPE -> {
                        activeShape?.let {
                            if (hypot((it.x2 - it.x1).toDouble(), (it.y2 - it.y1).toDouble()) > 4.0) {
                                page.shapes.add(it); invalidateCache(); onPageMutated?.invoke(page, true)
                            }
                            activeShape = null; invalidate()
                        }
                    }
                    DrawingTool.ERASER -> {
                        invalidateCache(); onPageMutated?.invoke(page, true)
                        if (autoSelectPreviousTool && previousNonEraserTool != DrawingTool.ERASER) {
                            val prev = previousNonEraserTool
                            activeTool = prev
                            onAutoSwitchTool?.invoke(prev)
                            onStatus?.invoke("Auto-switched back to ${prev.label}")
                        }
                    }
                    DrawingTool.LASSO -> handleLassoUp()
                    else -> Unit
                }
            }
        }
        return true
    }

    private fun RectF.insetSafe(d: Float): RectF = RectF(left + d, top + d, right - d, bottom - d)

    private fun handleTextBoxTap(pt: PointF, lid: String) {
        val existing = page.textBoxes.lastOrNull { it.frame().contains(pt.x, pt.y) && !it.locked }
        if (existing != null) {
            onRequestEditText?.invoke("Edit Text Note", existing.text) { updated ->
                val fmt = formatBullets(updated)
                if (fmt.isEmpty()) page.textBoxes.remove(existing) else existing.text = fmt
                invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
            }
        } else {
            onRequestEditText?.invoke("New Text Note (use '- ' for bullets)", "") { entered ->
                val fmt = formatBullets(entered)
                if (fmt.isNotEmpty()) {
                    page.textBoxes.add(NoteTextBox(layerID = lid, text = fmt, colorInt = activeColor, fontSize = max(15f, strokeWidth * 5f), x = max(16f, min(pt.x, page.width - 240f)), y = max(16f, min(pt.y, page.height - 80f))))
                    invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
                }
            }
        }
    }

    private fun handleStickyTap(pt: PointF, lid: String) {
        val existing = page.stickies.lastOrNull { it.frame().contains(pt.x, pt.y) && !it.locked }
        if (existing != null) {
            onRequestEditText?.invoke("Edit Sticky Note", existing.text) { updated ->
                val fmt = formatBullets(updated)
                if (fmt.isEmpty()) page.stickies.remove(existing) else existing.text = fmt
                invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
            }
        } else {
            onRequestEditText?.invoke("New Sticky Note", "• ") { entered ->
                val fmt = formatBullets(entered)
                if (fmt.isNotEmpty() && fmt != "•") {
                    page.stickies.add(NoteSticky(layerID = lid, text = fmt, bgHex = activeStickyHex, x = max(16f, min(pt.x - 90f, page.width - 200f)), y = max(16f, min(pt.y - 70f, page.height - 170f))))
                    invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
                }
            }
        }
    }

    private fun formatBullets(raw: String): String =
        raw.lines().joinToString("\n") { line ->
            when {
                line.startsWith("- ") -> "• " + line.drop(2)
                line.startsWith("  - ") -> "    ◦ " + line.drop(4)
                else -> line
            }
        }.trim()

    private fun handleLassoDown(pt: PointF) {
        val selRect = selectionBounds()
        if (!sel.isEmpty() && RectF(selRect.left - 18f, selRect.top - 18f, selRect.right + 18f, selRect.bottom + 18f).contains(pt.x, pt.y)) {
            draggingSelection = true; lastDragPt.set(pt.x, pt.y); return
        }
        sel.clear()
        page.tables.lastOrNull { it.frame().contains(pt.x, pt.y) && page.isLayerVisible(it.layerID) }?.let { tb ->
            sel.tableIDs.add(tb.id)
            if (!tb.locked) {
                val cW = tb.width / max(1, tb.cols); val cH = tb.height / max(1, tb.rows)
                val col = min(tb.cols - 1, max(0, ((pt.x - tb.x) / cW).toInt()))
                val row = min(tb.rows - 1, max(0, ((pt.y - tb.y) / cH).toInt()))
                val cur = tb.cells.getOrNull(row)?.getOrNull(col) ?: ""
                onRequestEditText?.invoke("Edit Cell (R${row + 1}, C${col + 1})", cur) { txt ->
                    if (row < tb.cells.size && col < tb.cells[row].size) {
                        tb.cells[row][col] = txt.trim()
                        invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
                    }
                }
            }
            invalidateCache(); invalidate(); return
        }
        page.stickies.lastOrNull { it.frame().contains(pt.x, pt.y) && page.isLayerVisible(it.layerID) }?.let {
            sel.stickyIDs.add(it.id); draggingSelection = !it.locked; lastDragPt.set(pt.x, pt.y); invalidateCache(); invalidate(); return
        }
        page.images.lastOrNull { it.frame().contains(pt.x, pt.y) && page.isLayerVisible(it.layerID) }?.let {
            sel.imageIDs.add(it.id); draggingSelection = !it.locked; lastDragPt.set(pt.x, pt.y); invalidateCache(); invalidate(); return
        }
        page.textBoxes.lastOrNull { it.frame().contains(pt.x, pt.y) && page.isLayerVisible(it.layerID) }?.let {
            sel.textIDs.add(it.id); draggingSelection = !it.locked; lastDragPt.set(pt.x, pt.y); invalidateCache(); invalidate(); return
        }
        page.shapes.lastOrNull { it.boundingBox().contains(pt.x, pt.y) && page.isLayerVisible(it.layerID) }?.let {
            sel.shapeIDs.add(it.id); draggingSelection = !it.locked; lastDragPt.set(pt.x, pt.y); invalidateCache(); invalidate(); return
        }
        lassoPathPoints.clear(); lassoPathPoints.add(pt); invalidate()
    }

    private fun handleLassoMove(pt: PointF) {
        if (draggingSelection) {
            var dx = pt.x - lastDragPt.x; var dy = pt.y - lastDragPt.y
            lastDragPt.set(pt.x, pt.y); snapGuideX = null; snapGuideY = null
            if (snappingEnabled) {
                val r = selectionBounds()
                val ncx = r.centerX() + dx; val ncy = r.centerY() + dy
                if (abs(ncx - page.width * 0.5f) < 7f) { dx += page.width * 0.5f - ncx; snapGuideX = page.width * 0.5f }
                if (abs(ncy - page.height * 0.5f) < 7f) { dy += page.height * 0.5f - ncy; snapGuideY = page.height * 0.5f }
            }
            translateSelection(dx, dy); invalidateCache(); invalidate()
        } else {
            lassoPathPoints.add(pt); invalidate()
        }
    }

    private fun handleLassoUp() {
        if (draggingSelection) {
            draggingSelection = false; snapGuideX = null; snapGuideY = null
            invalidateCache(); invalidate(); onPageMutated?.invoke(page, true); return
        }
        if (lassoPathPoints.size >= 3) {
            var minX = Float.MAX_VALUE; var maxX = -Float.MAX_VALUE
            var minY = Float.MAX_VALUE; var maxY = -Float.MAX_VALUE
            for (p in lassoPathPoints) {
                if (p.x < minX) minX = p.x; if (p.x > maxX) maxX = p.x
                if (p.y < minY) minY = p.y; if (p.y > maxY) maxY = p.y
            }
            val box = RectF(minX, minY, maxX, maxY)
            page.strokes.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.boundingBox()) }.forEach { sel.strokeIDs.add(it.id) }
            page.shapes.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.boundingBox()) }.forEach { sel.shapeIDs.add(it.id) }
            page.textBoxes.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.frame()) }.forEach { sel.textIDs.add(it.id) }
            page.stickies.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.frame()) }.forEach { sel.stickyIDs.add(it.id) }
            page.tables.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.frame()) }.forEach { sel.tableIDs.add(it.id) }
            page.images.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.frame()) }.forEach { sel.imageIDs.add(it.id) }
            val cnt = sel.strokeIDs.size + sel.shapeIDs.size + sel.textIDs.size + sel.stickyIDs.size + sel.tableIDs.size + sel.imageIDs.size
            if (cnt > 0) onStatus?.invoke("Selected $cnt item(s) — Drag, Lock, Rotate, ✨ Straighten, or Delete")
        }
        lassoPathPoints.clear(); invalidateCache(); invalidate()
    }

    private fun selectionBounds(): RectF {
        val r = RectF(); var first = true
        fun add(b: RectF) { if (first) { r.set(b); first = false } else r.union(b) }
        page.strokes.filter { sel.strokeIDs.contains(it.id) }.forEach { add(it.boundingBox()) }
        page.shapes.filter { sel.shapeIDs.contains(it.id) }.forEach { add(it.boundingBox()) }
        page.textBoxes.filter { sel.textIDs.contains(it.id) }.forEach { add(it.frame()) }
        page.stickies.filter { sel.stickyIDs.contains(it.id) }.forEach { add(it.frame()) }
        page.tables.filter { sel.tableIDs.contains(it.id) }.forEach { add(it.frame()) }
        page.images.filter { sel.imageIDs.contains(it.id) }.forEach { add(it.frame()) }
        return r
    }

    private fun translateSelection(dx: Float, dy: Float) {
        page.strokes.filter { sel.strokeIDs.contains(it.id) && !it.locked }.forEach { s -> s.points.forEach { it.x += dx; it.y += dy } }
        page.shapes.filter { sel.shapeIDs.contains(it.id) && !it.locked }.forEach { it.x1 += dx; it.y1 += dy; it.x2 += dx; it.y2 += dy }
        page.textBoxes.filter { sel.textIDs.contains(it.id) && !it.locked }.forEach { it.x += dx; it.y += dy }
        page.stickies.filter { sel.stickyIDs.contains(it.id) && !it.locked }.forEach { it.x += dx; it.y += dy }
        page.tables.filter { sel.tableIDs.contains(it.id) && !it.locked }.forEach { it.x += dx; it.y += dy }
        page.images.filter { sel.imageIDs.contains(it.id) && !it.locked }.forEach { it.x += dx; it.y += dy }
    }

    private fun strokeMatchesEraserFilter(st: InkStroke): Boolean {
        val isHi = st.toolKind.startsWith("highlighter")
        val isPencil = st.toolKind == "pencil"
        val isTape = st.toolKind == "tape"
        return when (eraserFilter) {
            EraserFilter.ALL -> true
            EraserFilter.HIGHLIGHTER_ONLY -> isHi
            EraserFilter.PENCIL_ONLY -> isPencil
            EraserFilter.TAPE_ONLY -> isTape
            EraserFilter.INK_ONLY -> !isHi && !isTape
            EraserFilter.SHAPES_ONLY -> false
        }
    }

    private fun eraseAt(pt: PointF) {
        val baseR = if (eraserSize == EraserSize.AUTO) max(10f, min(36f, 18f / max(0.5f, zoomScale))) else eraserSize.radius
        var changed = false

        if (eraserFilter != EraserFilter.SHAPES_ONLY) {
            if (eraseEntireStroke) {
                val before = page.strokes.size
                page.strokes.removeAll { st ->
                    if (st.locked || page.isLayerLocked(st.layerID) || !page.isLayerVisible(st.layerID)) return@removeAll false
                    if (!strokeMatchesEraserFilter(st)) return@removeAll false
                    st.points.any { hypot((it.x - pt.x).toDouble(), (it.y - pt.y).toDouble()) <= baseR + st.width * 0.5f }
                }
                if (page.strokes.size != before) changed = true
            } else {
                // Partial Stroke Segment Eraser: trims ONLY touched points and splits surviving pieces cleanly!
                val rebuilt = mutableListOf<InkStroke>()
                for (st in page.strokes) {
                    if (st.locked || page.isLayerLocked(st.layerID) || !page.isLayerVisible(st.layerID) || !strokeMatchesEraserFilter(st)) {
                        rebuilt.add(st); continue
                    }
                    val hitR = baseR + st.width * 0.45f
                    if (!st.boundingBox().insetSafe(-hitR).contains(pt.x, pt.y)) {
                        rebuilt.add(st); continue
                    }
                    val segs = mutableListOf<MutableList<InkPoint>>()
                    var cur = mutableListOf<InkPoint>()
                    var hitAny = false
                    for (p in st.points) {
                        if (hypot((p.x - pt.x).toDouble(), (p.y - pt.y).toDouble()) <= hitR) {
                            hitAny = true
                            if (cur.size >= 2) segs.add(cur)
                            cur = mutableListOf()
                        } else {
                            cur.add(p)
                        }
                    }
                    if (cur.size >= 2) segs.add(cur)
                    if (!hitAny) {
                        rebuilt.add(st)
                    } else {
                        changed = true
                        for (seg in segs) {
                            rebuilt.add(st.copy(id = UUID.randomUUID().toString(), points = seg))
                        }
                    }
                }
                if (changed) { page.strokes.clear(); page.strokes.addAll(rebuilt) }
            }
        }

        if (eraserFilter == EraserFilter.ALL || eraserFilter == EraserFilter.SHAPES_ONLY) {
            val beforeSh = page.shapes.size
            page.shapes.removeAll { sh ->
                if (sh.locked || page.isLayerLocked(sh.layerID) || !page.isLayerVisible(sh.layerID)) return@removeAll false
                val b = sh.boundingBox()
                RectF(b.left - baseR * 0.5f, b.top - baseR * 0.5f, b.right + baseR * 0.5f, b.bottom + baseR * 0.5f).contains(pt.x, pt.y)
            }
            if (page.shapes.size != beforeSh) changed = true
        }

        if (changed) { invalidateCache(); invalidate() }
    }

    private fun addLaser(pt: PointF) {
        laserPoints.add(pt to System.currentTimeMillis())
        handler.removeCallbacks(laserTicker)
        handler.postDelayed(laserTicker, 35)
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawRect(0f, 0f, width.toFloat(), height.toFloat(), bgCanvasPaint)

        if (cacheDirty || cachedBitmap == null) {
            sel.audioReplayTime = audioReplayTime
            cachedBitmap?.recycle()
            cachedBitmap = PageRenderer.renderOffscreenCache(page, min(2.0f, zoomScale * resources.displayMetrics.density * 0.65f), store, sel)
            cacheDirty = false
        }

        canvas.save()
        canvas.translate(panX, panY)
        canvas.scale(zoomScale, zoomScale)

        canvas.drawRect(6f, 8f, page.width + 6f, page.height + 8f, shadowPaint)
        val bmp = cachedBitmap
        if (bmp != null) {
            canvas.drawBitmap(bmp, null, RectF(0f, 0f, page.width, page.height), null)
        } else {
            PageRenderer.drawPage(page, canvas, store, sel)
        }

        activeStroke?.let { PageRenderer.drawStroke(it, canvas) }
        activeShape?.let { PageRenderer.drawShape(it, canvas) }

        snapGuideX?.let { canvas.drawLine(it, 0f, it, page.height, guidePaint) }
        snapGuideY?.let { canvas.drawLine(0f, it, page.width, it, guidePaint) }

        if (lassoPathPoints.size >= 2) {
            val lp = Path().apply {
                moveTo(lassoPathPoints[0].x, lassoPathPoints[0].y)
                for (i in 1 until lassoPathPoints.size) lineTo(lassoPathPoints[i].x, lassoPathPoints[i].y)
                close()
            }
            canvas.drawPath(lp, lassoFillPaint)
            canvas.drawPath(lp, lassoStrokePaint)
        }

        if (laserPoints.size >= 2) {
            val now = System.currentTimeMillis()
            for (i in 1 until laserPoints.size) {
                val (p0, t0) = laserPoints[i - 1]; val (p1, _) = laserPoints[i]
                val a = max(0f, 1f - (now - t0) / 1100f)
                laserPaint.color = Color.argb((255 * a).toInt(), 255, 42, 56)
                laserPaint.strokeWidth = 4.5f * a + 1.5f
                canvas.drawLine(p0.x, p0.y, p1.x, p1.y, laserPaint)
            }
        }

        // Translucent Interactive Ruler Overlay (Screenshot 4)
        if (rulerVisible) {
            PageRenderer.drawRuler(canvas, rulerCenterX, rulerCenterY, rulerAngleDeg, rulerLength, rulerThickness)
        }
        canvas.restore()
    }
}
