// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 (Android Tablet) — MainActivity with Multi-Tab Bar, Two-Level Tablet Toolbar,
// Dedicated Reading Mode, Collapsible Context Search Sidebar, Layers Manager, Meeting Assistant,
// Calendar Sync, ChatGPT/Claude Markdown Connector, Auto-Backup, and Vector/Flattened PDF Export.

package org.unixnu.focusnotes

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Bundle
import android.text.Editable
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.widget.*
import kotlin.math.roundToInt

class MainActivity : Activity() {
    companion object {
        private const val REQ_IMPORT_PDF = 1001
        private const val REQ_INSERT_IMAGE = 1002
        private const val REQ_EXPORT_VECTOR_PDF = 1003
        private const val REQ_EXPORT_FLATTENED_PDF = 1004
        private const val REQ_PERM_AUDIO = 2001
        private const val REQ_PERM_CALENDAR = 2002
    }

    private lateinit var store: NotesStore
    private lateinit var audioController: MeetingAudioController
    private lateinit var canvasView: NoteCanvasView

    private lateinit var sidebarLayout: LinearLayout
    private lateinit var row2Scroll: HorizontalScrollView
    private lateinit var tabBarLayout: LinearLayout
    private lateinit var notebookListLayout: LinearLayout
    private lateinit var searchEdit: EditText
    private lateinit var pageLabel: TextView
    private lateinit var statusLabel: TextView
    private lateinit var readBtn: Button
    private lateinit var layerBtn: Button
    private lateinit var snapBtn: Button
    private lateinit var palmBtn: Button
    private lateinit var recBtn: Button
    private lateinit var playBtn: Button
    private val toolButtons = mutableMapOf<DrawingTool, Button>()

    private var sidebarVisible = true
    private var readingMode = false
    private val openTabIDs = mutableListOf<String>()
    private var activeNotebookIndex = 0
    private var activePageIndex = 0
    private val undoStack = ArrayDeque<NotePage>()
    private val redoStack = ArrayDeque<NotePage>()

    private val palette = listOf(
        "Ink" to Color.rgb(24, 30, 44),
        "Blue" to Color.rgb(28, 92, 224),
        "Red" to Color.rgb(220, 44, 56),
        "Green" to Color.rgb(20, 144, 88),
        "Amber" to Color.rgb(240, 158, 16),
        "Violet" to Color.rgb(128, 56, 218),
        "Yellow" to Color.rgb(252, 224, 52),
        "White" to Color.rgb(250, 250, 250)
    )

    private val currentNotebook: Notebook?
        get() = store.notebooks.getOrNull(activeNotebookIndex)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        store = NotesStore(this)
        audioController = MeetingAudioController(store).apply {
            onStatus = { msg -> setStatus(msg) }
        }
        if (store.notebooks.isNotEmpty()) openTabIDs.add(store.notebooks[0].id)

        setContentView(buildRootUI())
        loadNotebook(0, 0)

        // Support "Open With Focus Notes" for PDFs from Android file managers
        if (intent?.action == Intent.ACTION_VIEW && intent.data != null) {
            importPdfFromUri(intent.data!!)
        }
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).roundToInt()

    private fun styledBtn(text: String, accent: Boolean = false, onClick: () -> Unit): Button =
        Button(this).apply {
            this.text = text
            isAllCaps = false
            textSize = 12f
            setTextColor(Color.WHITE)
            setPadding(dp(10), dp(4), dp(10), dp(4))
            minWidth = dp(38)
            minimumWidth = dp(38)
            minHeight = dp(34)
            minimumHeight = dp(34)
            background = GradientDrawable().apply {
                cornerRadius = dp(8).toFloat()
                setColor(if (accent) Color.rgb(37, 99, 235) else Color.rgb(42, 50, 66))
                setStroke(1, Color.argb(60, 255, 255, 255))
            }
            setOnClickListener { onClick() }
        }

    private fun buildRootUI(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(17, 24, 39))
        }

        // LEVEL 1 TOOLBAR: Sidebar, Multi-Tab Bar, Reading Mode, Undo/Redo, Page Nav, Template, PDF Export, Backup
        val row1Scroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(Color.rgb(22, 29, 44))
        }
        val row1 = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(6), dp(8), dp(6))
        }

        fun addR1(v: View) {
            row1.addView(v, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(6)
            })
        }

        addR1(styledBtn("☰") { toggleSidebar() })
        tabBarLayout = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        addR1(tabBarLayout)

        readBtn = styledBtn("📖 Read") { toggleReadingMode() }
        addR1(readBtn)
        addR1(styledBtn("↶") { undo() })
        addR1(styledBtn("↷") { redo() })
        addR1(styledBtn("◀") { prevPage() })
        pageLabel = TextView(this).apply {
            text = "1 / 1"; setTextColor(Color.WHITE); textSize = 12.5f
            setPadding(dp(4), 0, dp(4), 0)
        }
        addR1(pageLabel)
        addR1(styledBtn("▶") { nextPage() })
        addR1(styledBtn("+Pg") { addNewPage() })
        addR1(styledBtn("−") { canvasView.setZoom(canvasView.zoomScale - 0.15f) })
        addR1(styledBtn("+") { canvasView.setZoom(canvasView.zoomScale + 0.15f) })
        addR1(styledBtn("Paper") { showTemplateDialog() })
        addR1(styledBtn("PDF↓", accent = true) { showPdfExportDialog() })
        addR1(styledBtn("☁️") { showBackupDialog() })
        row1Scroll.addView(row1)
        root.addView(row1Scroll, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))

        // LEVEL 2 TOOLBAR (Responsive Editing & Smart Tools — collapses automatically in Reading Mode!)
        row2Scroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(Color.rgb(28, 36, 54))
        }
        val row2 = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(5), dp(8), dp(5))
        }

        fun addR2(v: View) {
            row2.addView(v, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(5)
            })
        }

        for (tool in DrawingTool.values()) {
            val b = styledBtn("${tool.icon} ${tool.label}") {
                canvasView.activeTool = tool
                updateToolHighlights()
                setStatus("Tool: ${tool.label}")
            }
            toolButtons[tool] = b
            addR2(b)
        }

        addR2(styledBtn("Shape") { showShapeKindDialog() })
        addR2(styledBtn("+Conn") { canvasView.addConnectedDiagramNode() })
        addR2(styledBtn("Eraser Mode") { showEraserFilterDialog() })

        // Color Swatches
        for ((name, colorInt) in palette) {
            val sw = View(this).apply {
                background = GradientDrawable().apply {
                    shape = GradientDrawable.OVAL
                    setColor(colorInt)
                    setStroke(dp(2), Color.argb(150, 255, 255, 255))
                }
                setOnClickListener {
                    canvasView.activeColor = colorInt
                    canvasView.activeStickyHex = NoteCodec.toHex(colorInt)
                    if (canvasView.hasSelection()) canvasView.recolorSelection(colorInt)
                    setStatus("Color: $name (${NoteCodec.toHex(colorInt)})")
                }
            }
            row2.addView(sw, LinearLayout.LayoutParams(dp(24), dp(24)).apply { marginEnd = dp(5) })
        }

        addR2(styledBtn("Size") { showStrokeSizeDialog() })
        addR2(styledBtn("⊞ Table") { canvasView.insertTable(3, 3) })
        layerBtn = styledBtn("🗂️ L1") { showLayersDialog() }
        addR2(layerBtn)

        snapBtn = styledBtn("🧲 Snap", accent = true) {
            canvasView.snappingEnabled = !canvasView.snappingEnabled
            setBtnAccent(snapBtn, canvasView.snappingEnabled)
            setStatus(if (canvasView.snappingEnabled) "🧲 Object Snapping ON" else "🧲 Object Snapping OFF")
        }
        addR2(snapBtn)

        addR2(styledBtn("🔒 Lock") { canvasView.toggleLockSelection() })
        addR2(styledBtn("↻ 15°") { canvasView.rotateSelection(15f) })
        addR2(styledBtn("✨ Straighten") { canvasView.smartStraightenSelection() })
        addR2(styledBtn("🗑 Del") { canvasView.deleteSelection() })

        recBtn = styledBtn("🎙️ Rec") { toggleRecording() }
        addR2(recBtn)
        playBtn = styledBtn("▶️ Replay") { togglePlayback() }
        addR2(playBtn)
        addR2(styledBtn("📝 Sum") { showMeetingSummaryDialog() })
        addR2(styledBtn("📅 Cal") { syncCalendar() })
        addR2(styledBtn("🤖 AI") { showAIDialog() })
        addR2(styledBtn("🖼️ Img") { pickImage() })

        palmBtn = styledBtn("✋ Palm") {
            canvasView.palmRejectionEnabled = !canvasView.palmRejectionEnabled
            setBtnAccent(palmBtn, canvasView.palmRejectionEnabled)
            setStatus(if (canvasView.palmRejectionEnabled) "✋ Palm Rejection ON (Focus Pen / Stylus Only)" else "✋ Palm Rejection OFF")
        }
        addR2(palmBtn)

        row2Scroll.addView(row2)
        root.addView(row2Scroll, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))

        // MAIN CONTENT SPLIT (Sidebar + Canvas)
        val contentRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }

        sidebarLayout = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(20, 26, 39))
            setPadding(dp(8), dp(8), dp(8), dp(8))
        }
        sidebarLayout.addView(TextView(this).apply {
            text = "Focus Notes Pro 2.0"
            setTextColor(Color.WHITE); textSize = 15f; setTypeface(null, android.graphics.Typeface.BOLD)
            setPadding(dp(4), 0, 0, dp(6))
        })

        searchEdit = EditText(this).apply {
            hint = "Context Search…"
            setHintTextColor(Color.rgb(148, 163, 184))
            setTextColor(Color.WHITE)
            textSize = 12.5f
            setPadding(dp(10), dp(6), dp(10), dp(6))
            background = GradientDrawable().apply { cornerRadius = dp(8).toFloat(); setColor(Color.rgb(32, 40, 58)) }
            addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
                override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) { rebuildSidebarList() }
                override fun afterTextChanged(s: Editable?) {}
            })
        }
        sidebarLayout.addView(searchEdit, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { bottomMargin = dp(6) })

        val createRow1 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        createRow1.addView(styledBtn("+ Note") { promptNewNotebook() }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(4) })
        createRow1.addView(styledBtn("Board") { createWhiteboard() }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(4) })
        createRow1.addView(styledBtn("Plan") { createDailyPlanner() }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        sidebarLayout.addView(createRow1, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { bottomMargin = dp(4) })

        val createRow2 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        createRow2.addView(styledBtn("Import PDF") { pickPdf() }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(4) })
        createRow2.addView(styledBtn("🎨 Folder") { showFolderColorDialog() }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        sidebarLayout.addView(createRow2, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { bottomMargin = dp(8) })

        val sideScroll = ScrollView(this)
        notebookListLayout = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        sideScroll.addView(notebookListLayout)
        sidebarLayout.addView(sideScroll, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))

        contentRow.addView(sidebarLayout, LinearLayout.LayoutParams(dp(248), LinearLayout.LayoutParams.MATCH_PARENT))

        canvasView = NoteCanvasView(this, store).apply {
            currentRecordingOffsetProvider = { audioController.currentRecordingOffsetSec }
            onStatus = { setStatus(it) }
            onPageMutated = { updated, pushUndo -> handlePageMutated(updated, pushUndo) }
            onRequestEditText = { title, initial, onSave -> showTextEditDialog(title, initial, onSave) }
        }
        contentRow.addView(canvasView, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f))

        root.addView(contentRow, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))

        statusLabel = TextView(this).apply {
            text = "Focus Notes Pro 2.0 (Android Tablet) • 120Hz+ Focus Pen • 4x Lighter CPU Canvas • 100% Free & Offline"
            setTextColor(Color.rgb(160, 174, 192))
            textSize = 11.5f
            setPadding(dp(10), dp(4), dp(10), dp(4))
            setBackgroundColor(Color.rgb(15, 20, 32))
        }
        root.addView(statusLabel, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))

        updateToolHighlights()
        return root
    }

    private fun setBtnAccent(b: Button, active: Boolean) {
        (b.background as? GradientDrawable)?.setColor(if (active) Color.rgb(37, 99, 235) else Color.rgb(42, 50, 66))
    }

    private fun updateToolHighlights() {
        for ((t, b) in toolButtons) setBtnAccent(b, t == canvasView.activeTool)
    }

    private fun setStatus(msg: String) {
        runOnUiThread { statusLabel.text = msg }
    }

    // MARK: - Multi-Tab, Sidebar & Page Navigation

    private fun loadNotebook(nbIndex: Int, pageIdx: Int) {
        val nb = store.notebooks.getOrNull(nbIndex) ?: return
        activeNotebookIndex = nbIndex
        if (!openTabIDs.contains(nb.id)) openTabIDs.add(nb.id)
        activePageIndex = pageIdx.coerceIn(0, (nb.pages.size - 1).coerceAtLeast(0))
        undoStack.clear(); redoStack.clear()
        audioController.stopPlayback()
        displayCurrentPage()
        rebuildTabBar()
        rebuildSidebarList()
    }

    private fun displayCurrentPage() {
        val nb = currentNotebook ?: return
        val pg = nb.pages.getOrNull(activePageIndex) ?: return
        canvasView.page = pg
        if (canvasView.activeLayerID == null || pg.layers.none { it.id == canvasView.activeLayerID }) {
            canvasView.activeLayerID = pg.ensureLayers()
        }
        pageLabel.text = "${activePageIndex + 1} / ${nb.pages.size}"
        updateLayerLabel()
    }

    private fun updateLayerLabel() {
        val pg = canvasView.page
        val idx = pg.layers.indexOfFirst { it.id == canvasView.activeLayerID }.coerceAtLeast(0)
        val lock = if (pg.layers.getOrNull(idx)?.isLocked == true) "🔒" else ""
        layerBtn.text = "🗂️ L${idx + 1}/${pg.layers.size}$lock"
    }

    private fun handlePageMutated(updated: NotePage, pushUndo: Boolean) {
        val nb = currentNotebook ?: return
        if (pushUndo && activePageIndex < nb.pages.size) {
            undoStack.addLast(nb.pages[activePageIndex].deepCopy())
            if (undoStack.size > 35) undoStack.removeFirst()
            redoStack.clear()
        }
        nb.pages[activePageIndex] = updated
        store.save(nb)
        activeNotebookIndex = store.notebooks.indexOfFirst { it.id == nb.id }.coerceAtLeast(0)
        rebuildSidebarList()
    }

    private fun rebuildTabBar() {
        tabBarLayout.removeAllViews()
        val curId = currentNotebook?.id
        openTabIDs.retainAll { id -> store.notebooks.any { it.id == id } }
        if (openTabIDs.isEmpty() && store.notebooks.isNotEmpty()) openTabIDs.add(store.notebooks[0].id)

        openTabIDs.take(5).forEachIndexed { idx, id ->
            val nb = store.notebooks.firstOrNull { it.id == id } ?: return@forEachIndexed
            val isCur = (id == curId)
            val label = if (nb.title.length > 14) nb.title.take(14) + "…" else nb.title
            val b = styledBtn(if (isCur) "● $label" else label, accent = isCur) {
                val nbIdx = store.notebooks.indexOfFirst { it.id == id }
                if (nbIdx >= 0) loadNotebook(nbIdx, 0)
            }
            tabBarLayout.addView(b, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginEnd = dp(3) })
            if (openTabIDs.size > 1) {
                val close = styledBtn("×") {
                    openTabIDs.removeAt(idx)
                    if (curId == id) {
                        val nextId = openTabIDs.firstOrNull()
                        val nextIdx = store.notebooks.indexOfFirst { it.id == nextId }
                        if (nextIdx >= 0) loadNotebook(nextIdx, 0)
                    } else rebuildTabBar()
                }
                tabBarLayout.addView(close, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginEnd = dp(5) })
            }
        }
    }

    private fun rebuildSidebarList() {
        notebookListLayout.removeAllViews()
        val q = searchEdit.text.toString().trim()
        if (q.isNotEmpty()) {
            val hits = SmartEngine.contextSearch(q, store.notebooks)
            setStatus("Context Search: ${hits.size} match(es)")
            for (hit in hits) {
                notebookListLayout.addView(makeSidebarRow(hit.notebook.title, hit.snippet, Color.rgb(37, 99, 235), false) {
                    val idx = store.notebooks.indexOfFirst { it.id == hit.notebook.id }
                    if (idx >= 0) loadNotebook(idx, hit.pageIndex)
                })
            }
            return
        }
        store.notebooks.forEachIndexed { idx, nb ->
            val dotColor = store.getFolderColor(nb.folder, nb.coverHex)
            notebookListLayout.addView(makeSidebarRow(nb.title, "${nb.folder} • ${nb.pages.size}p", dotColor, idx == activeNotebookIndex) {
                loadNotebook(idx, 0)
            })
        }
    }

    private fun makeSidebarRow(title: String, subtitle: String, dotColor: Int, selected: Boolean, onClick: () -> Unit): View {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(8), dp(8), dp(8))
            background = GradientDrawable().apply {
                cornerRadius = dp(8).toFloat()
                setColor(if (selected) Color.argb(65, 37, 99, 235) else Color.TRANSPARENT)
            }
            setOnClickListener { onClick() }
        }
        val dot = View(this).apply {
            background = GradientDrawable().apply { shape = GradientDrawable.OVAL; setColor(dotColor) }
        }
        row.addView(dot, LinearLayout.LayoutParams(dp(10), dp(10)).apply { marginEnd = dp(8) })
        val col = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        col.addView(TextView(this).apply { text = title; setTextColor(Color.WHITE); textSize = 13f; maxLines = 1 })
        col.addView(TextView(this).apply { text = subtitle; setTextColor(Color.rgb(148, 163, 184)); textSize = 11f; maxLines = 1 })
        row.addView(col, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        return row
    }

    private fun toggleSidebar() {
        sidebarVisible = !sidebarVisible
        sidebarLayout.visibility = if (sidebarVisible) View.VISIBLE else View.GONE
    }

    private fun toggleReadingMode() {
        readingMode = !readingMode
        canvasView.readingMode = readingMode
        row2Scroll.visibility = if (readingMode) View.GONE else View.VISIBLE
        readBtn.text = if (readingMode) "✏️ Edit" else "📖 Read"
        setBtnAccent(readBtn, readingMode)
        setStatus(if (readingMode) "📖 Reading Mode ON — finger pans page smoothly" else "✏️ Editing Mode restored")
    }

    private fun undo() {
        val nb = currentNotebook ?: return
        if (undoStack.isEmpty()) return
        redoStack.addLast(nb.pages[activePageIndex].deepCopy())
        nb.pages[activePageIndex] = undoStack.removeLast()
        store.save(nb); displayCurrentPage(); setStatus("Undo")
    }

    private fun redo() {
        val nb = currentNotebook ?: return
        if (redoStack.isEmpty()) return
        undoStack.addLast(nb.pages[activePageIndex].deepCopy())
        nb.pages[activePageIndex] = redoStack.removeLast()
        store.save(nb); displayCurrentPage(); setStatus("Redo")
    }

    private fun prevPage() {
        if (activePageIndex > 0) { activePageIndex--; undoStack.clear(); redoStack.clear(); displayCurrentPage() }
    }

    private fun nextPage() {
        val nb = currentNotebook ?: return
        if (activePageIndex + 1 < nb.pages.size) { activePageIndex++; undoStack.clear(); redoStack.clear(); displayCurrentPage() }
    }

    private fun addNewPage() {
        val nb = currentNotebook ?: return
        nb.pages.add(activePageIndex + 1, NotePage.blank(nb.defaultTemplate))
        activePageIndex++
        store.save(nb); displayCurrentPage(); setStatus("Added Page ${activePageIndex + 1}")
    }

    // MARK: - Dialogs & Pickers

    private fun showTextEditDialog(title: String, initial: String, onSave: (String) -> Unit) {
        val et = EditText(this).apply {
            setText(initial); minLines = 3; gravity = Gravity.TOP or Gravity.START; setPadding(dp(14), dp(10), dp(14), dp(10))
        }
        AlertDialog.Builder(this).setTitle(title).setView(et)
            .setPositiveButton("Save") { _, _ -> onSave(et.text.toString()) }
            .setNegativeButton("Cancel", null).show()
    }

    private fun promptNewNotebook() {
        val et = EditText(this).apply { setText("Notebook ${store.notebooks.size + 1}") }
        AlertDialog.Builder(this).setTitle("New Notebook").setView(et)
            .setPositiveButton("Create") { _, _ ->
                val title = et.text.toString().trim().ifEmpty { "Untitled" }
                val nb = store.createNotebook(title, "My Notebooks", PaperTemplate.RULED, "#2563EB")
                val idx = store.notebooks.indexOfFirst { it.id == nb.id }
                if (idx >= 0) loadNotebook(idx, 0)
            }.setNegativeButton("Cancel", null).show()
    }

    private fun createWhiteboard() {
        val nb = store.createNotebook("Whiteboard ${store.notebooks.size + 1}", "My Notebooks", PaperTemplate.WHITEBOARD, "#0EA5E9")
        val idx = store.notebooks.indexOfFirst { it.id == nb.id }
        if (idx >= 0) loadNotebook(idx, 0)
        setStatus("Created Wide Whiteboard (2400×1600, 4x lighter CPU cache)")
    }

    private fun createDailyPlanner() {
        val nb = store.createNotebook("Daily Planner", "Planners", PaperTemplate.DAILY_PLANNER, "#D97706")
        val idx = store.notebooks.indexOfFirst { it.id == nb.id }
        if (idx >= 0) loadNotebook(idx, 0)
        setStatus("Created Daily Planner — tap 📅 Cal to import today's Calendar")
    }

    private fun showTemplateDialog() {
        val names = PaperTemplate.values().map { it.label }.toTypedArray()
        AlertDialog.Builder(this).setTitle("Page Paper Template").setItems(names) { _, which ->
            val nb = currentNotebook ?: return@setItems
            val tpl = PaperTemplate.values()[which]
            undoStack.addLast(nb.pages[activePageIndex].deepCopy())
            nb.pages[activePageIndex].template = tpl
            nb.pages[activePageIndex].width = tpl.defaultW
            nb.pages[activePageIndex].height = tpl.defaultH
            nb.defaultTemplate = tpl
            store.save(nb); displayCurrentPage(); setStatus("Template: ${tpl.label}")
        }.show()
    }

    private fun showShapeKindDialog() {
        val names = ShapeKind.values().map { it.label }.toTypedArray()
        AlertDialog.Builder(this).setTitle("Diagram / Shape Tool").setItems(names) { _, which ->
            canvasView.activeShapeKind = ShapeKind.values()[which]
            canvasView.activeTool = DrawingTool.SHAPE
            updateToolHighlights(); setStatus("Diagram Shape: ${canvasView.activeShapeKind.label}")
        }.show()
    }

    private fun showEraserFilterDialog() {
        val names = EraserFilter.values().map { it.label }.toTypedArray()
        AlertDialog.Builder(this).setTitle("Selective Eraser").setItems(names) { _, which ->
            canvasView.eraserFilter = EraserFilter.values()[which]
            canvasView.activeTool = DrawingTool.ERASER
            updateToolHighlights(); setStatus("Selective Eraser: ${canvasView.eraserFilter.label}")
        }.show()
    }

    private fun showStrokeSizeDialog() {
        val sizes = arrayOf("Fine (1.8px)", "Medium (3.2px)", "Bold (5.5px)", "Marker (9.0px)", "Brush (13.0px)")
        val vals = floatArrayOf(1.8f, 3.2f, 5.5f, 9.0f, 13.0f)
        AlertDialog.Builder(this).setTitle("Stroke Thickness").setItems(sizes) { _, w ->
            canvasView.strokeWidth = vals[w]
            canvasView.highlighterWidth = maxOf(14f, vals[w] * 5f)
            setStatus("Stroke thickness: ${sizes[w]}")
        }.show()
    }

    private fun showLayersDialog() {
        val nb = currentNotebook ?: return
        val pg = nb.pages[activePageIndex]
        pg.ensureLayers()
        val items = pg.layers.mapIndexed { i, l ->
            val act = if (l.id == canvasView.activeLayerID) "● " else "   "
            val vis = if (l.isVisible) "👁" else "🚫"
            val lck = if (l.isLocked) "🔒" else "🔓"
            "$act${l.name}  [$vis $lck]"
        }.toTypedArray()
        AlertDialog.Builder(this).setTitle("Layers Manager (Tap to Select/Toggle)")
            .setItems(items) { _, idx ->
                val layer = pg.layers[idx]
                AlertDialog.Builder(this).setTitle(layer.name)
                    .setItems(arrayOf("Set as Active Layer", if (layer.isVisible) "Hide Layer" else "Show Layer", if (layer.isLocked) "Unlock Layer" else "Lock Layer")) { _, opt ->
                        when (opt) {
                            0 -> canvasView.activeLayerID = layer.id
                            1 -> layer.isVisible = !layer.isVisible
                            2 -> layer.isLocked = !layer.isLocked
                        }
                        store.save(nb); canvasView.invalidateCache(); canvasView.invalidate(); updateLayerLabel()
                    }.show()
            }
            .setPositiveButton("+ Add Layer") { _, _ ->
                val nl = NoteLayer(name = "Layer ${pg.layers.size + 1}")
                pg.layers.add(nl); canvasView.activeLayerID = nl.id
                store.save(nb); updateLayerLabel(); setStatus("Added ${nl.name}")
            }
            .setNegativeButton("Done", null).show()
    }

    private fun showFolderColorDialog() {
        val folder = currentNotebook?.folder ?: "My Notebooks"
        val et = EditText(this).apply { hint = "#2563EB"; setText(NoteCodec.toHex(store.getFolderColor(folder, "#2563EB"))) }
        AlertDialog.Builder(this).setTitle("Folder HEX Color ($folder)").setView(et)
            .setPositiveButton("Save") { _, _ ->
                val hex = et.text.toString().trim()
                store.setFolderColor(folder, hex); rebuildSidebarList(); setStatus("🎨 Folder '$folder' color set to $hex")
            }.setNegativeButton("Cancel", null).show()
    }

    private fun showBackupDialog() {
        val opts = arrayOf("Backup All Notebooks Now", "Auto-Backup: Off", "Auto-Backup: Every 15 min (Battery-Saving)", "Auto-Backup: Hourly")
        AlertDialog.Builder(this).setTitle("Auto-Backup (${store.backupsDir.name})").setItems(opts) { _, w ->
            when (w) {
                0 -> setStatus("☁️ Backed up ${store.runBackupNow()} notebook(s)")
                1 -> { store.backupIntervalMinutes = 0; setStatus("☁️ Auto-Backup OFF") }
                2 -> { store.backupIntervalMinutes = 15; setStatus("☁️ Auto-Backup: Every 15 min") }
                3 -> { store.backupIntervalMinutes = 60; setStatus("☁️ Auto-Backup: Hourly") }
            }
        }.show()
    }

    // MARK: - Meeting Audio, Calendar Sync & AI Connector

    private fun toggleRecording() {
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), REQ_PERM_AUDIO); return
        }
        if (audioController.isRecording) {
            val clip = audioController.stopRecording()
            val nb = currentNotebook
            if (clip != null && nb != null) {
                nb.pages[activePageIndex].audioClips.add(clip)
                store.save(nb)
                recBtn.text = "🎙️ Rec"; setBtnAccent(recBtn, false)
                setStatus("Saved ${clip.durationSec.roundToInt()}s audio clip — tap ▶️ to replay strokes!")
            }
        } else if (audioController.startRecording()) {
            recBtn.text = "⏹ Stop"; setBtnAccent(recBtn, true)
        }
    }

    private fun togglePlayback() {
        if (audioController.isPlaying) {
            audioController.stopPlayback(); canvasView.audioReplayTime = null
            playBtn.text = "▶️ Replay"; return
        }
        val clip = canvasView.page.audioClips.lastOrNull()
        if (clip == null) { setStatus("Record a meeting clip with 🎙️ first"); return }
        playBtn.text = "⏹ Stop"
        audioController.play(clip) { sec ->
            runOnUiThread {
                canvasView.audioReplayTime = sec
                if (sec == null) playBtn.text = "▶️ Replay"
            }
        }
    }

    private fun showMeetingSummaryDialog() {
        showTextEditDialog("Paste or Dictate Meeting Transcript to Summarize", "") { raw ->
            val nb = currentNotebook ?: return@showTextEditDialog
            val summary = SmartEngine.extractiveSummary(raw)
            val lid = canvasView.activeLayerID ?: nb.pages[activePageIndex].ensureLayers()
            nb.pages[activePageIndex].audioClips.lastOrNull()?.let { it.transcript = raw; it.summary = summary }
            nb.pages[activePageIndex].textBoxes.add(NoteTextBox(
                layerID = lid, text = summary, colorInt = Color.rgb(15, 23, 42), fontSize = 14f,
                x = 64f, y = 110f, width = minOf(640f, nb.pages[activePageIndex].width - 128f), height = 260f
            ))
            store.save(nb); displayCurrentPage(); setStatus("📝 Inserted offline Meeting Summary")
        }
    }

    private fun syncCalendar() {
        if (checkSelfPermission(Manifest.permission.READ_CALENDAR) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.READ_CALENDAR), REQ_PERM_CALENDAR); return
        }
        val lines = SmartEngine.fetchTodayCalendar(this)
        val nb = currentNotebook ?: return
        if (lines.isEmpty()) { setStatus("📅 No calendar events scheduled today"); return }
        val lid = canvasView.activeLayerID ?: nb.pages[activePageIndex].ensureLayers()
        nb.pages[activePageIndex].textBoxes.add(NoteTextBox(
            layerID = lid, text = "TODAY'S CALENDAR\n" + lines.joinToString("\n"),
            colorInt = Color.rgb(30, 58, 138), fontSize = 14f,
            x = 82f, y = 130f, width = 320f, height = minOf(500f, lines.size * 28f + 56f)
        ))
        store.save(nb); displayCurrentPage(); setStatus("📅 Added ${lines.size} calendar event(s)")
    }

    private fun showAIDialog() {
        val opts = arrayOf("Copy Page Markdown for ChatGPT / Claude / Gemini", "Import AI Markdown / Table / Diagram (A -> B -> C)")
        AlertDialog.Builder(this).setTitle("AI Connector").setItems(opts) { _, w ->
            if (w == 0) {
                val md = SmartEngine.exportPageAsMarkdown(canvasView.page, currentNotebook?.title ?: "Note")
                val cm = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
                cm.setPrimaryClip(ClipData.newPlainText("Focus Notes Markdown", md))
                setStatus("🤖 Copied page Markdown (${md.length} chars) to Clipboard")
            } else {
                val cm = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
                val clip = cm.primaryClip?.getItemAt(0)?.text?.toString() ?: "- Key point 1\n- Key point 2\n\nIdea -> Design -> Build -> Ship"
                showTextEditDialog("Import AI Markdown / Table / Diagram", clip) { raw ->
                    val nb = currentNotebook ?: return@showTextEditDialog
                    val lid = canvasView.activeLayerID ?: nb.pages[activePageIndex].ensureLayers()
                    undoStack.addLast(nb.pages[activePageIndex].deepCopy())
                    val msg = SmartEngine.importMarkdown(raw, nb.pages[activePageIndex], lid)
                    store.save(nb); displayCurrentPage(); setStatus("🤖 $msg")
                }
            }
        }.show()
    }

    // MARK: - PDF Import, Image Insert & Vector / Flattened PDF Export

    private fun pickPdf() {
        startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE); type = "application/pdf"
        }, REQ_IMPORT_PDF)
    }

    private fun pickImage() {
        startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE); type = "image/*"
        }, REQ_INSERT_IMAGE)
    }

    private fun showPdfExportDialog() {
        val opts = arrayOf("Export Vector PDF (Sharp at Any Zoom)", "Export Flattened PDF (2× Exact Look)")
        AlertDialog.Builder(this).setTitle("Export PDF").setItems(opts) { _, w ->
            val title = (currentNotebook?.title ?: "FocusNote").replace(Regex("[^A-Za-z0-9._-]"), "_")
            val suffix = if (w == 0) "vector" else "flattened"
            val req = if (w == 0) REQ_EXPORT_VECTOR_PDF else REQ_EXPORT_FLATTENED_PDF
            startActivityForResult(Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE); type = "application/pdf"
                putExtra(Intent.EXTRA_TITLE, "$title-$suffix.pdf")
            }, req)
        }.show()
    }

    private fun importPdfFromUri(uri: Uri) {
        val fname = store.importUriAsset(uri, "pdf") ?: run { setStatus("Failed to import PDF"); return }
        val count = minOf(120, store.getPdfPageCount(fname))
        if (count <= 0) { setStatus("PDF has no readable pages"); return }
        val pages = MutableList(count) { i -> NotePage.blank(PaperTemplate.BLANK).apply { pdfFilename = fname; pdfPageIndex = i } }
        val nb = Notebook(title = "PDF ${store.notebooks.size + 1}", folder = "PDFs", coverHex = "#DC2626", defaultTemplate = PaperTemplate.BLANK, pages = pages)
        store.save(nb)
        val idx = store.notebooks.indexOfFirst { it.id == nb.id }
        if (idx >= 0) loadNotebook(idx, 0)
        setStatus("Imported PDF ($count pages) — draw & highlight directly on every page")
    }

    @Deprecated("Standard Activity result handler without AndroidX bloat")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        val uri = data?.data ?: return
        if (resultCode != RESULT_OK) return
        when (requestCode) {
            REQ_IMPORT_PDF -> importPdfFromUri(uri)
            REQ_INSERT_IMAGE -> {
                val fname = store.importUriAsset(uri, "png") ?: return
                val bmp = store.loadImage(fname) ?: return
                canvasView.insertImage(fname, bmp)
            }
            REQ_EXPORT_VECTOR_PDF, REQ_EXPORT_FLATTENED_PDF -> {
                val nb = currentNotebook ?: return
                val mode = if (requestCode == REQ_EXPORT_VECTOR_PDF) PdfExportMode.VECTOR else PdfExportMode.FLATTENED
                val ok = contentResolver.openOutputStream(uri)?.use { out -> PageRenderer.exportPdf(nb, store, mode, out) } == true
                setStatus(if (ok) "Exported ${mode.name.lowercase()} PDF cleanly!" else "PDF export failed")
            }
        }
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (grantResults.firstOrNull() == PackageManager.PERMISSION_GRANTED) {
            if (requestCode == REQ_PERM_AUDIO) toggleRecording()
            if (requestCode == REQ_PERM_CALENDAR) syncCalendar()
        }
    }
}
