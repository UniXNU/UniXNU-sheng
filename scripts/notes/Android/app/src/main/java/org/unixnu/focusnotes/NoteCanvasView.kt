// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 (Android Tablet) — 120Hz+ Focus Pen / Stylus Canvas with 4x Lighter Offscreen Cache,
// Hardware Palm Rejection, Pinch-Zoom & 2-Finger Pan, Selective Eraser, Object Snapping, Lock, Rotation,
// Quick Diagramming, Tables, Sticky Notes, Smart Straighten & Fading Laser.

package org.unixnu.focusnotes

import android.content.Context
import android.graphics.*
import android.os.Handler
import android.os.Looper
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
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
    var activeTool: DrawingTool = DrawingTool.FOUNTAIN
        set(value) {
            field = value
            if (value != DrawingTool.LASSO) { sel.clear(); invalidateCache() }
            invalidate()
        }
    var eraserFilter: EraserFilter = EraserFilter.ALL
    var activeShapeKind: ShapeKind = ShapeKind.CARD
    var activeColor: Int = Color.rgb(24, 30, 44)
    var activeStickyHex: String = "#FEF08A"
    var strokeWidth: Float = 3.2f
    var highlighterWidth: Float = 18f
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
    private val lassoPathPoints = mutableListOf<PointF>()
    private val sel = SelectionState()
    private var draggingSelection = false
    private var lastDragPt = PointF()
    private var snapGuideX: Float? = null
    private var snapGuideY: Float? = null
    private var tempEraser = false

    // Multi-touch pan / zoom
    private var isPanning = false
    private var lastPanFocusX = 0f
    private var lastPanFocusY = 0f

    // Fading laser trail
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
            val oldScale = zoomScale
            val next = max(0.35f, min(3.5f, zoomScale * detector.scaleFactor))
            val fx = detector.focusX
            val fy = detector.focusY
            panX = fx - (fx - panX) * (next / oldScale)
            panY = fy - (fy - panY) * (next / oldScale)
            zoomScale = next
            invalidateCache()
            invalidate()
            return true
        }
    })

    fun invalidateCache() {
        cacheDirty = true
    }

    fun setZoom(scale: Float) {
        zoomScale = max(0.35f, min(3.5f, scale))
        centerPageInView()
        invalidateCache()
        invalidate()
    }

    fun fitPageToViewIfNeeded() {
        if (width <= 0 || height <= 0) return
        val fitScale = min((width - 40f) / page.width, (height - 40f) / page.height)
        zoomScale = max(0.4f, min(1.5f, fitScale))
        centerPageInView()
        hasInitializedViewport = true
    }

    private fun centerPageInView() {
        val scaledW = page.width * zoomScale
        val scaledH = page.height * zoomScale
        panX = max(20f, (width - scaledW) * 0.5f)
        panY = max(20f, (height - scaledH) * 0.5f)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        if (!hasInitializedViewport && w > 0 && h > 0) fitPageToViewIfNeeded()
    }

    private fun screenToPage(sx: Float, sy: Float): PointF =
        PointF((sx - panX) / zoomScale, (sy - panY) / zoomScale)

    // MARK: - Selection & Pro Smart Operations

    fun hasSelection(): Boolean = !sel.isEmpty()

    fun deleteSelection() {
        if (sel.isEmpty()) { onStatus?.invoke("Use Lasso to select items first"); return }
        page.strokes.removeAll { sel.strokeIDs.contains(it.id) && !it.locked }
        page.shapes.removeAll { sel.shapeIDs.contains(it.id) && !it.locked }
        page.textBoxes.removeAll { sel.textIDs.contains(it.id) && !it.locked }
        page.stickies.removeAll { sel.stickyIDs.contains(it.id) && !it.locked }
        page.tables.removeAll { sel.tableIDs.contains(it.id) && !it.locked }
        page.images.removeAll { sel.imageIDs.contains(it.id) && !it.locked }
        sel.clear()
        invalidateCache(); invalidate()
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

        invalidateCache(); invalidate()
        onPageMutated?.invoke(page, true)
        onStatus?.invoke(if (target) "🔒 Locked selected object(s)" else "🔓 Unlocked selected object(s)")
    }

    fun rotateSelection(degrees: Float) {
        if (sel.isEmpty()) { onStatus?.invoke("Select a shape, sticky, text, or image first to rotate"); return }
        page.shapes.filter { sel.shapeIDs.contains(it.id) && !it.locked }.forEach { it.rotationDeg = (it.rotationDeg + degrees) % 360f }
        page.textBoxes.filter { sel.textIDs.contains(it.id) && !it.locked }.forEach { it.rotationDeg = (it.rotationDeg + degrees) % 360f }
        page.stickies.filter { sel.stickyIDs.contains(it.id) && !it.locked }.forEach { it.rotationDeg = (it.rotationDeg + degrees) % 360f }
        page.images.filter { sel.imageIDs.contains(it.id) && !it.locked }.forEach { it.rotationDeg = (it.rotationDeg + degrees) % 360f }
        invalidateCache(); invalidate()
        onPageMutated?.invoke(page, true)
    }

    fun recolorSelection(colorInt: Int) {
        if (sel.isEmpty()) return
        page.strokes.filter { sel.strokeIDs.contains(it.id) && !it.locked }.forEach { it.colorInt = colorInt }
        page.shapes.filter { sel.shapeIDs.contains(it.id) && !it.locked }.forEach { it.colorInt = colorInt }
        page.textBoxes.filter { sel.textIDs.contains(it.id) && !it.locked }.forEach { it.colorInt = colorInt }
        val hex = NoteCodec.toHex(colorInt)
        page.stickies.filter { sel.stickyIDs.contains(it.id) && !it.locked }.forEach { it.bgHex = hex }
        invalidateCache(); invalidate()
        onPageMutated?.invoke(page, true)
    }

    fun smartStraightenSelection() {
        val targets = page.strokes.filter { sel.strokeIDs.contains(it.id) && !it.locked }
        if (targets.isEmpty()) { onStatus?.invoke("Lasso handwritten strokes first, then tap ✨"); return }
        val neat = SmartEngine.straightenStrokes(targets).associateBy { it.id }
        for (i in page.strokes.indices) {
            neat[page.strokes[i].id]?.let { page.strokes[i] = it }
        }
        invalidateCache(); invalidate()
        onPageMutated?.invoke(page, true)
        onStatus?.invoke("✨ Smart Ink straightened & smoothed ${targets.size} stroke(s)")
    }

    fun addConnectedDiagramNode() {
        val src = page.shapes.firstOrNull { sel.shapeIDs.contains(it.id) }
            ?: page.shapes.lastOrNull { it.kind != ShapeKind.ARROW && it.kind != ShapeKind.LINE }
        if (src == null) { onStatus?.invoke("Draw or select a Diagram shape first, then tap +Conn"); return }
        val bb = src.boundingBox()
        val w = max(110f, bb.width() - 16f)
        val h = max(52f, bb.height() - 16f)
        val gap = 52f
        val nx = min(page.width - w - 24f, bb.right + gap)
        val ny = bb.top + 8f
        val lid = activeLayerID ?: page.ensureLayers()

        val arrow = NoteShape(
            layerID = lid, kind = ShapeKind.ARROW, colorInt = src.colorInt, width = max(2.2f, src.width),
            x1 = bb.right - 6f, y1 = bb.centerY(), x2 = nx - 4f, y2 = ny + h * 0.5f
        )
        val node = NoteShape(
            layerID = lid, kind = if (src.kind == ShapeKind.ARROW) ShapeKind.CARD else src.kind,
            colorInt = src.colorInt, width = src.width, x1 = nx, y1 = ny, x2 = nx + w, y2 = ny + h,
            label = "Step ${page.shapes.size + 1}"
        )
        page.shapes.add(arrow); page.shapes.add(node)
        sel.clear(); sel.shapeIDs.add(node.id)
        invalidateCache(); invalidate()
        onPageMutated?.invoke(page, true)
        onStatus?.invoke("Added connected diagram node")
    }

    fun insertTable(rows: Int = 3, cols: Int = 3) {
        val lid = activeLayerID ?: page.ensureLayers()
        val cells = MutableList(rows) { r -> MutableList(cols) { c -> if (r == 0) "Col ${c + 1}" else "" } }
        val tb = NoteTable(
            layerID = lid, rows = rows, cols = cols, cells = cells,
            x = 84f, y = 140f, width = min(560f, page.width - 160f), height = rows * 44f
        )
        page.tables.add(tb)
        activeTool = DrawingTool.LASSO
        sel.clear(); sel.tableIDs.add(tb.id)
        invalidateCache(); invalidate()
        onPageMutated?.invoke(page, true)
        onStatus?.invoke("Inserted ${rows}×${cols} table — tap cell with Lasso to edit")
    }

    fun insertImage(filename: String, bmp: Bitmap) {
        val ratio = if (bmp.width > 0) bmp.height.toFloat() / bmp.width.toFloat() else 0.75f
        val w = min(page.width * 0.52f, max(180f, bmp.width.toFloat()))
        val h = min(page.height * 0.50f, w * ratio)
        val lid = activeLayerID ?: page.ensureLayers()
        val item = NoteImageItem(
            layerID = lid, filename = filename,
            x = (page.width - w) * 0.5f, y = (page.height - h) * 0.35f, width = w, height = h
        )
        page.images.add(item)
        activeTool = DrawingTool.LASSO
        sel.clear(); sel.imageIDs.add(item.id)
        invalidateCache(); invalidate()
        onPageMutated?.invoke(page, true)
        onStatus?.invoke("Image inserted — drag, rotate, or lock with Lasso")
    }

    // MARK: - Touch & Hardware Stylus Handling

    override fun onTouchEvent(event: MotionEvent): Boolean {
        scaleDetector.onTouchEvent(event)

        // Two-finger pan & pinch zoom always works (even with Palm Rejection ON!)
        if (event.pointerCount >= 2) {
            activeStroke = null; activeShape = null; tempEraser = false
            val fx = (event.getX(0) + event.getX(1)) * 0.5f
            val fy = (event.getY(0) + event.getY(1)) * 0.5f
            when (event.actionMasked) {
                MotionEvent.ACTION_POINTER_DOWN -> {
                    isPanning = true; lastPanFocusX = fx; lastPanFocusY = fy
                }
                MotionEvent.ACTION_MOVE -> if (isPanning) {
                    panX += fx - lastPanFocusX; panY += fy - lastPanFocusY
                    lastPanFocusX = fx; lastPanFocusY = fy
                    invalidate()
                }
                MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    isPanning = false
                }
            }
            return true
        }
        if (isPanning) {
            if (event.actionMasked == MotionEvent.ACTION_UP || event.actionMasked == MotionEvent.ACTION_CANCEL) isPanning = false
            return true
        }

        val toolType = event.getToolType(0)
        val isStylus = (toolType == MotionEvent.TOOL_TYPE_STYLUS || toolType == MotionEvent.TOOL_TYPE_ERASER)

        // In Reading Mode, single-finger scrolls/pans the document smoothly unless using Highlighter/Laser
        if (readingMode && activeTool != DrawingTool.HIGHLIGHTER && activeTool != DrawingTool.LASER) {
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> { lastPanFocusX = event.x; lastPanFocusY = event.y }
                MotionEvent.ACTION_MOVE -> {
                    panX += event.x - lastPanFocusX; panY += event.y - lastPanFocusY
                    lastPanFocusX = event.x; lastPanFocusY = event.y
                    invalidate()
                }
            }
            return true
        }

        // Hardware Palm Rejection: ignore single-finger touch when Palm Lock is active
        if (palmRejectionEnabled && !isStylus) return true

        val pt = screenToPage(event.x, event.y)
        val pressure = if (event.pressure > 0.01f) min(1f, event.pressure) else 0.62f
        val lid = activeLayerID ?: page.ensureLayers()

        val stylusEraserPressed = toolType == MotionEvent.TOOL_TYPE_ERASER ||
            (event.buttonState and (MotionEvent.BUTTON_STYLUS_PRIMARY or MotionEvent.BUTTON_STYLUS_SECONDARY)) != 0

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                if (page.isLayerLocked(lid) && activeTool != DrawingTool.LASSO && activeTool != DrawingTool.LASER) {
                    onStatus?.invoke("Active layer is locked — switch or unlock in Layers")
                    return true
                }
                if (stylusEraserPressed) {
                    tempEraser = true; eraseAt(pt); return true
                }
                when (activeTool) {
                    DrawingTool.FOUNTAIN, DrawingTool.BALLPOINT, DrawingTool.HIGHLIGHTER -> {
                        val kind = when (activeTool) {
                            DrawingTool.FOUNTAIN -> "fountain"
                            DrawingTool.HIGHLIGHTER -> "highlighter"
                            else -> "ballpoint"
                        }
                        val w = if (activeTool == DrawingTool.HIGHLIGHTER) highlighterWidth else strokeWidth
                        activeStroke = InkStroke(
                            layerID = lid, toolKind = kind, colorInt = activeColor, width = w,
                            points = mutableListOf(InkPoint(pt.x, pt.y, pressure)),
                            audioOffsetSec = currentRecordingOffsetProvider?.invoke()
                        )
                        invalidate()
                    }
                    DrawingTool.SHAPE -> {
                        activeShape = NoteShape(
                            layerID = lid, kind = activeShapeKind, colorInt = activeColor, width = strokeWidth,
                            x1 = pt.x, y1 = pt.y, x2 = pt.x, y2 = pt.y
                        )
                        invalidate()
                    }
                    DrawingTool.ERASER -> eraseAt(pt)
                    DrawingTool.LASSO -> handleLassoDown(pt)
                    DrawingTool.TEXT_BOX -> handleTextBoxTap(pt, lid)
                    DrawingTool.STICKY -> handleStickyTap(pt, lid)
                    DrawingTool.LASER -> addLaser(pt)
                }
            }

            MotionEvent.ACTION_MOVE -> {
                if (tempEraser) { eraseAt(pt); return true }
                when (activeTool) {
                    DrawingTool.FOUNTAIN, DrawingTool.BALLPOINT, DrawingTool.HIGHLIGHTER -> {
                        val st = activeStroke ?: return true
                        // Consume 120–240Hz batched historical stylus samples for ultra-smooth Focus Pen curves!
                        for (h in 0 until event.historySize) {
                            val hp = screenToPage(event.getHistoricalX(0, h), event.getHistoricalY(0, h))
                            val hPres = max(0.05f, min(1f, event.getHistoricalPressure(0, h)))
                            val last = st.points.last()
                            if (hypot((hp.x - last.x).toDouble(), (hp.y - last.y).toDouble()) >= 1.1) {
                                st.points.add(InkPoint(hp.x, hp.y, hPres))
                            }
                        }
                        val last = st.points.last()
                        if (hypot((pt.x - last.x).toDouble(), (pt.y - last.y).toDouble()) >= 1.1) {
                            st.points.add(InkPoint(pt.x, pt.y, pressure))
                        }
                        invalidate()
                    }
                    DrawingTool.SHAPE -> {
                        activeShape?.let { it.x2 = pt.x; it.y2 = pt.y; invalidate() }
                    }
                    DrawingTool.ERASER -> eraseAt(pt)
                    DrawingTool.LASSO -> handleLassoMove(pt)
                    DrawingTool.LASER -> addLaser(pt)
                    else -> Unit
                }
            }

            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                if (tempEraser) {
                    tempEraser = false; invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
                    return true
                }
                when (activeTool) {
                    DrawingTool.FOUNTAIN, DrawingTool.BALLPOINT, DrawingTool.HIGHLIGHTER -> {
                        activeStroke?.let {
                            page.strokes.add(it); activeStroke = null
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
                    DrawingTool.ERASER -> { invalidateCache(); onPageMutated?.invoke(page, true) }
                    DrawingTool.LASSO -> handleLassoUp()
                    else -> Unit
                }
            }
        }
        return true
    }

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
                    page.textBoxes.add(NoteTextBox(
                        layerID = lid, text = fmt, colorInt = activeColor, fontSize = max(15f, strokeWidth * 5f),
                        x = max(16f, min(pt.x, page.width - 240f)), y = max(16f, min(pt.y, page.height - 80f))
                    ))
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
                    page.stickies.add(NoteSticky(
                        layerID = lid, text = fmt, bgHex = activeStickyHex,
                        x = max(16f, min(pt.x - 90f, page.width - 200f)),
                        y = max(16f, min(pt.y - 70f, page.height - 170f))
                    ))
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
            draggingSelection = true
            lastDragPt.set(pt.x, pt.y)
            return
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
        lassoPathPoints.clear()
        lassoPathPoints.add(pt)
        invalidate()
    }

    private fun handleLassoMove(pt: PointF) {
        if (draggingSelection) {
            var dx = pt.x - lastDragPt.x
            var dy = pt.y - lastDragPt.y
            lastDragPt.set(pt.x, pt.y)
            snapGuideX = null; snapGuideY = null
            if (snappingEnabled) {
                val r = selectionBounds()
                val ncx = r.centerX() + dx; val ncy = r.centerY() + dy
                val tol = 7f
                if (abs(ncx - page.width * 0.5f) < tol) { dx += page.width * 0.5f - ncx; snapGuideX = page.width * 0.5f }
                if (abs(ncy - page.height * 0.5f) < tol) { dy += page.height * 0.5f - ncy; snapGuideY = page.height * 0.5f }
            }
            translateSelection(dx, dy)
            invalidateCache(); invalidate()
        } else {
            lassoPathPoints.add(pt)
            invalidate()
        }
    }

    private fun handleLassoUp() {
        if (draggingSelection) {
            draggingSelection = false; snapGuideX = null; snapGuideY = null
            invalidateCache(); invalidate(); onPageMutated?.invoke(page, true)
            return
        }
        if (lassoPathPoints.size >= 3) {
            var minX = Float.MAX_VALUE; var maxX = -Float.MAX_VALUE
            var minY = Float.MAX_VALUE; var maxY = -Float.MAX_VALUE
            for (p in lassoPathPoints) {
                if (p.x < minX) minX = p.x; if (p.x > maxX) maxX = p.x
                if (p.y < minY) minY = p.y; if (p.y > maxY) maxY = p.y
            }
            val box = RectF(minX, minY, maxX, maxY)
            page.strokes.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.boundingBox()) }
                .forEach { sel.strokeIDs.add(it.id) }
            page.shapes.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.boundingBox()) }
                .forEach { sel.shapeIDs.add(it.id) }
            page.textBoxes.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.frame()) }
                .forEach { sel.textIDs.add(it.id) }
            page.stickies.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.frame()) }
                .forEach { sel.stickyIDs.add(it.id) }
            page.tables.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.frame()) }
                .forEach { sel.tableIDs.add(it.id) }
            page.images.filter { page.isLayerVisible(it.layerID) && !page.isLayerLocked(it.layerID) && RectF.intersects(box, it.frame()) }
                .forEach { sel.imageIDs.add(it.id) }
            val cnt = sel.strokeIDs.size + sel.shapeIDs.size + sel.textIDs.size + sel.stickyIDs.size + sel.tableIDs.size + sel.imageIDs.size
            if (cnt > 0) onStatus?.invoke("Selected $cnt item(s) — Drag, Lock, Rotate, ✨ Straighten, or Delete")
        }
        lassoPathPoints.clear()
        invalidateCache(); invalidate()
    }

    private fun selectionBounds(): RectF {
        val r = RectF()
        var first = true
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

    private fun eraseAt(pt: PointF) {
        val radius = max(16f, strokeWidth * 3.8f)
        val beforeS = page.strokes.size; val beforeSh = page.shapes.size
        if (eraserFilter != EraserFilter.SHAPES_ONLY) {
            page.strokes.removeAll { st ->
                if (st.locked || page.isLayerLocked(st.layerID) || !page.isLayerVisible(st.layerID)) return@removeAll false
                if (eraserFilter == EraserFilter.INK_ONLY && st.toolKind == "highlighter") return@removeAll false
                if (eraserFilter == EraserFilter.HIGHLIGHTER_ONLY && st.toolKind != "highlighter") return@removeAll false
                st.points.any { hypot((it.x - pt.x).toDouble(), (it.y - pt.y).toDouble()) <= radius + st.width * 0.5f }
            }
        }
        if (eraserFilter == EraserFilter.ALL || eraserFilter == EraserFilter.SHAPES_ONLY) {
            page.shapes.removeAll { sh ->
                if (sh.locked || page.isLayerLocked(sh.layerID) || !page.isLayerVisible(sh.layerID)) return@removeAll false
                val b = sh.boundingBox()
                RectF(b.left - 8f, b.top - 8f, b.right + 8f, b.bottom + 8f).contains(pt.x, pt.y)
            }
        }
        if (page.strokes.size != beforeS || page.shapes.size != beforeSh) {
            invalidateCache(); invalidate()
        }
    }

    private fun addLaser(pt: PointF) {
        laserPoints.add(pt to System.currentTimeMillis())
        handler.removeCallbacks(laserTicker)
        handler.postDelayed(laserTicker, 35)
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawRect(0f, 0f, width.toFloat(), height.toFloat(), bgCanvasPaint)

        // 4x Lighter CPU Performance: rebuild offscreen Bitmap ONLY when committed page layers change!
        if (cacheDirty || cachedBitmap == null) {
            sel.audioReplayTime = audioReplayTime
            cachedBitmap?.recycle()
            cachedBitmap = PageRenderer.renderOffscreenCache(page, min(2.0f, zoomScale * resources.displayMetrics.density * 0.65f), store, sel)
            cacheDirty = false
        }

        canvas.save()
        canvas.translate(panX, panY)
        canvas.scale(zoomScale, zoomScale)

        // Page drop shadow
        canvas.drawRect(6f, 8f, page.width + 6f, page.height + 8f, shadowPaint)

        val bmp = cachedBitmap
        if (bmp != null) {
            canvas.drawBitmap(bmp, null, RectF(0f, 0f, page.width, page.height), null)
        } else {
            PageRenderer.drawPage(page, canvas, store, sel)
        }

        // Active live overlays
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
                val (p0, t0) = laserPoints[i - 1]
                val (p1, _) = laserPoints[i]
                val a = max(0f, 1f - (now - t0) / 1100f)
                laserPaint.color = Color.argb((255 * a).toInt(), 255, 42, 56)
                laserPaint.strokeWidth = 4.5f * a + 1.5f
                canvas.drawLine(p0.x, p0.y, p1.x, p1.y, laserPaint)
            }
        }
        canvas.restore()
    }
}
