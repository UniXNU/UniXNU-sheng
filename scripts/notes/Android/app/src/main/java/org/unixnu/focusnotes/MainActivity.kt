// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.1 (Android Tablet) — MainActivity with:
// • Sleek Floating Left-Edge Quick Color & Thickness Pill (Pen / Highlighter / Study Tape)
// • Interactive Pen, Highlighter & Eraser Precision Sheets (Noteshelf/GoodNotes-style toggles & tip cards)
// • Floating Bottom Tablet Tool Dock + Interactive Translucent Ruler Controls
// • Visual Page Grid Overview, Multi-Tab Bar, Two-Level Toolbar, Dedicated Reading Mode,
//   Context Search, Layers Manager, Meeting Assistant, Calendar Sync, AI Connector & Dual PDF Export.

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
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.text.Editable
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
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
    private lateinit var floatingColorPill: LinearLayout
    private lateinit var floatingBottomDock: LinearLayout
    private lateinit var rulerMiniBar: LinearLayout
    private lateinit var searchEdit: EditText
    private lateinit var pageLabel: TextView
    private lateinit var statusLabel: TextView
    private lateinit var readBtn: Button
    private lateinit var rulerBtn: Button
    private lateinit var layerBtn: Button
    private lateinit var snapBtn: Button
    private lateinit var palmBtn: Button
    private lateinit var recBtn: Button
    private lateinit var playBtn: Button
    private val toolButtons = mutableMapOf<DrawingTool, Button>()
    private val dockToolButtons = mutableMapOf<DrawingTool, Button>()

    private var sidebarVisible = false // Start spacious on tablets like Screenshots 1-4; 1 tap ☰ opens Notebooks
    private var readingMode = false
    private var dockVisible = true
    private val openTabIDs = mutableListOf<String>()
    private var activeNotebookIndex = 0
    private var activePageIndex = 0
    private val undoStack = ArrayDeque<NotePage>()
    private val redoStack = ArrayDeque<NotePage>()

    private val penQuickColors = mutableListOf(
        Color.rgb(37, 99, 235),  // Blue
        Color.rgb(16, 148, 86),  // Emerald Green
        Color.rgb(220, 38, 38),  // Red
        Color.rgb(24, 30, 44)    // Ink Black
    )
    private val highlighterQuickColors = mutableListOf(
        Color.rgb(250, 204, 21), // Yellow
        Color.rgb(139, 124, 214),// Lavender
        Color.rgb(219, 84, 152), // Pink
        Color.rgb(163, 230, 53)  // Lime Green
    )
    private val tapeQuickColors = mutableListOf(
        Color.rgb(245, 158, 11), // Amber
        Color.rgb(56, 189, 248), // Sky
        Color.rgb(52, 211, 153), // Mint
        Color.rgb(244, 114, 182) // Rose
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

        val rootView = buildRootUI()
        setContentView(rootView)
        applySystemBarInsets(rootView)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.insetsController?.setSystemBarsAppearance(
                0,
                WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS or WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS
            )
        }
        loadNotebook(0, 0)

        if (intent?.action == Intent.ACTION_VIEW && intent.data != null) {
            importPdfFromUri(intent.data!!)
        }
    }

    @Suppress("DEPRECATION")
    private fun applySystemBarInsets(rootView: View) {
        rootView.setOnApplyWindowInsetsListener { v, insets ->
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                val sys = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                v.setPadding(sys.left, sys.top, sys.right, sys.bottom)
            } else {
                v.setPadding(
                    insets.systemWindowInsetLeft,
                    insets.systemWindowInsetTop,
                    insets.systemWindowInsetRight,
                    insets.systemWindowInsetBottom
                )
            }
            insets
        }
        rootView.post { rootView.requestApplyInsets() }
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).roundToInt()

    private fun styledBtn(text: String, accent: Boolean = false, onClick: () -> Unit): Button =
        Button(this).apply {
            this.text = text
            isAllCaps = false
            textSize = 12f
            setTextColor(Color.WHITE)
            setPadding(dp(10), dp(4), dp(10), dp(4))
            minWidth = dp(38); minimumWidth = dp(38)
            minHeight = dp(34); minimumHeight = dp(34)
            background = GradientDrawable().apply {
                cornerRadius = dp(9).toFloat()
                setColor(if (accent) Color.rgb(14, 165, 233) else Color.rgb(40, 44, 52))
                setStroke(1, Color.argb(55, 255, 255, 255))
            }
            setOnClickListener { onClick() }
        }

    private fun buildRootUI(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(20, 22, 26))
        }

        // LEVEL 1 TOP BAR (Compact & Clean like Screenshots 1-4: Sidebar, Page Grid, Undo/Redo, Tabs, +Page, Reading Mode, PDF, Backup)
        val row1Scroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(Color.rgb(24, 26, 30))
        }
        val row1 = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(6), dp(8), dp(6))
        }
        fun addR1(v: View) {
            row1.addView(v, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginEnd = dp(6) })
        }

        addR1(styledBtn("☰") { toggleSidebar() })
        addR1(styledBtn("⊞ Pages") { showPageGridDialog() })
        addR1(styledBtn("↶") { undo() })
        addR1(styledBtn("↷") { redo() })

        tabBarLayout = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        addR1(tabBarLayout)

        addR1(styledBtn("◀") { prevPage() })
        pageLabel = TextView(this).apply {
            text = "1 / 1"; setTextColor(Color.WHITE); textSize = 12.5f
            setPadding(dp(4), 0, dp(4), 0)
        }
        addR1(pageLabel)
        addR1(styledBtn("▶") { nextPage() })
        addR1(styledBtn("+Pg") { addNewPage() })
        addR1(styledBtn("⊡ Fit") { canvasView.fitPageToViewIfNeeded(); canvasView.invalidate() })

        readBtn = styledBtn("⊘ Read") { toggleReadingMode() }
        addR1(readBtn)
        addR1(styledBtn("Paper") { showTemplateDialog() })
        addR1(styledBtn("PDF↓", accent = true) { showPdfExportDialog() })
        addR1(styledBtn("☁️") { showBackupDialog() })
        row1Scroll.addView(row1)
        root.addView(row1Scroll, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))

        // LEVEL 2 PRO TOOLBAR (Smart Tools, Ruler, Layers, Meeting Assistant, Calendar, AI, Palm Lock)
        row2Scroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(Color.rgb(30, 32, 37))
        }
        val row2 = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(5), dp(8), dp(5))
        }
        fun addR2(v: View) {
            row2.addView(v, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginEnd = dp(5) })
        }

        for (tool in DrawingTool.values()) {
            val b = styledBtn("${tool.icon} ${tool.label}") { onToolButtonClicked(tool) }
            toolButtons[tool] = b
            addR2(b)
        }

        rulerBtn = styledBtn("📏 Ruler") { toggleRuler() }
        addR2(rulerBtn)
        addR2(styledBtn("Shape") { showShapeKindDialog() })
        addR2(styledBtn("+Conn") { canvasView.addConnectedDiagramNode() })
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
            setStatus(if (canvasView.palmRejectionEnabled) "✋ Palm Rejection ON (Stylus Only)" else "✋ Palm Rejection OFF")
        }
        addR2(palmBtn)

        row2Scroll.addView(row2)
        root.addView(row2Scroll, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))

        // MAIN WORKSPACE: Collapsible Sidebar + Canvas FrameLayout with Floating Quick Pill, Ruler Bar & Bottom Dock
        val contentRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }

        sidebarLayout = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(22, 24, 30))
            setPadding(dp(8), dp(8), dp(8), dp(8))
            visibility = if (sidebarVisible) View.VISIBLE else View.GONE
        }
        sidebarLayout.addView(TextView(this).apply {
            text = "Focus Notes Pro 2.1"
            setTextColor(Color.WHITE); textSize = 15f; setTypeface(null, Typeface.BOLD)
            setPadding(dp(4), 0, 0, dp(6))
        })

        searchEdit = EditText(this).apply {
            hint = "Context Search…"
            setHintTextColor(Color.rgb(148, 163, 184))
            setTextColor(Color.WHITE)
            textSize = 12.5f
            setPadding(dp(10), dp(6), dp(10), dp(6))
            background = GradientDrawable().apply { cornerRadius = dp(8).toFloat(); setColor(Color.rgb(36, 40, 50)) }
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

        // Canvas + Floating Overlays FrameLayout
        val canvasFrame = FrameLayout(this)

        canvasView = NoteCanvasView(this, store).apply {
            currentRecordingOffsetProvider = { audioController.currentRecordingOffsetSec }
            onStatus = { setStatus(it) }
            onPageMutated = { updated, pushUndo -> handlePageMutated(updated, pushUndo) }
            onRequestEditText = { title, initial, onSave -> showTextEditDialog(title, initial, onSave) }
            onAutoSwitchTool = { newTool ->
                runOnUiThread {
                    updateToolHighlights()
                    rebuildFloatingColorPill()
                }
            }
        }
        canvasFrame.addView(canvasView, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))

        // FLOATING LEFT-EDGE QUICK COLOR & THICKNESS PILL (Screenshots 2 & 3!)
        floatingColorPill = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(7), dp(10), dp(7), dp(10))
            background = GradientDrawable().apply {
                cornerRadius = dp(24).toFloat()
                setColor(Color.argb(232, 30, 32, 36))
                setStroke(1, Color.argb(70, 255, 255, 255))
            }
            elevation = dp(8).toFloat()
        }
        canvasFrame.addView(floatingColorPill, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT).apply {
            gravity = Gravity.START or Gravity.CENTER_VERTICAL
            marginStart = dp(10)
        })

        // FLOATING RULER ANGLE BAR (shown when Ruler is active!)
        rulerMiniBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(5), dp(8), dp(5))
            visibility = View.GONE
            background = GradientDrawable().apply {
                cornerRadius = dp(18).toFloat()
                setColor(Color.argb(232, 30, 32, 36))
                setStroke(1, Color.argb(70, 255, 255, 255))
            }
            elevation = dp(8).toFloat()
        }
        listOf("-15°" to -15f, "-1°" to -1f, "0°" to 0f, "+1°" to 1f, "+15°" to 15f, "45°" to 45f, "90°" to 90f).forEach { (lbl, deg) ->
            val b = styledBtn(lbl) {
                when (lbl) {
                    "0°" -> { canvasView.rulerAngleDeg = 0f; canvasView.invalidate() }
                    "45°" -> { canvasView.rulerAngleDeg = 45f; canvasView.invalidate() }
                    "90°" -> { canvasView.rulerAngleDeg = 90f; canvasView.invalidate() }
                    else -> canvasView.rotateRuler(deg)
                }
                setStatus("📏 Ruler angle: ${canvasView.rulerAngleDeg.roundToInt()}° — draw along top/bottom edge to snap!")
            }
            rulerMiniBar.addView(b, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginEnd = dp(4) })
        }
        rulerMiniBar.addView(styledBtn("✕") { toggleRuler() })
        canvasFrame.addView(rulerMiniBar, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT).apply {
            gravity = Gravity.TOP or Gravity.CENTER_HORIZONTAL
            topMargin = dp(10)
        })

        // FLOATING BOTTOM COMPACT TABLET TOOL DOCK (Screenshot 4!)
        floatingBottomDock = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(10), dp(6), dp(10), dp(6))
            background = GradientDrawable().apply {
                cornerRadius = dp(20).toFloat()
                setColor(Color.argb(236, 26, 28, 32))
                setStroke(1, Color.argb(75, 255, 255, 255))
            }
            elevation = dp(10).toFloat()
        }
        val dockTools = listOf(DrawingTool.PEN, DrawingTool.HIGHLIGHTER, DrawingTool.TAPE, DrawingTool.ERASER, DrawingTool.LASSO, DrawingTool.STICKY, DrawingTool.SHAPE)
        for (dt in dockTools) {
            val b = styledBtn(dt.icon) { onToolButtonClicked(dt) }
            dockToolButtons[dt] = b
            floatingBottomDock.addView(b, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginEnd = dp(5) })
        }
        floatingBottomDock.addView(styledBtn("📏") { toggleRuler() }, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginEnd = dp(5) })
        floatingBottomDock.addView(styledBtn("🤖") { showAIDialog() }, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { marginEnd = dp(5) })
        floatingBottomDock.addView(styledBtn("×") {
            dockVisible = false
            floatingBottomDock.visibility = View.GONE
            setStatus("Floating dock hidden — tap ⊘ Read twice or use top toolbar")
        })
        canvasFrame.addView(floatingBottomDock, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT).apply {
            gravity = Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
            bottomMargin = dp(14)
        })

        contentRow.addView(canvasFrame, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f))
        root.addView(contentRow, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))

        statusLabel = TextView(this).apply {
            text = "Tip: Tap active Pen / Highlighter / Eraser again for Tip, Straight-Line, Hold-to-Shape, Scribble-Erase & Selective Erase settings!"
            setTextColor(Color.rgb(160, 174, 192))
            textSize = 11.5f
            setPadding(dp(10), dp(4), dp(10), dp(4))
            setBackgroundColor(Color.rgb(16, 18, 22))
        }
        root.addView(statusLabel, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))

        updateToolHighlights()
        rebuildFloatingColorPill()
        return root
    }

    // MARK: - Tool Selection & Noteshelf-Style Precision Settings Sheets (Screenshots 1–3!)

    private fun onToolButtonClicked(tool: DrawingTool) {
        val alreadyActive = (canvasView.activeTool == tool)
        canvasView.activeTool = tool
        updateToolHighlights()
        rebuildFloatingColorPill()

        // Tapping active Pen / Highlighter / Eraser opens its dedicated Precision Sheet (Screenshots 1, 2, 3)!
        if (alreadyActive) {
            when (tool) {
                DrawingTool.PEN -> showPenSettingsSheet()
                DrawingTool.HIGHLIGHTER -> showHighlighterSettingsSheet()
                DrawingTool.ERASER -> showEraserSettingsSheet()
                DrawingTool.SHAPE -> showShapeKindDialog()
                else -> Unit
            }
        } else {
            val hint = when (tool) {
                DrawingTool.PEN -> "Pen (${canvasView.activePenTip.label}) — tap Pen again for Ballpoint/Fountain/Fineliner/Pencil & gestures"
                DrawingTool.HIGHLIGHTER -> "Highlighter (${canvasView.activeHighlighterTip.label}) — tap again for Chisel/Round & Straight Lines"
                DrawingTool.ERASER -> "Eraser (${canvasView.eraserSize.label}, ${canvasView.eraserFilter.label}) — tap again for settings"
                DrawingTool.TAPE -> "🩹 Study Tape — drag to mask answers; tap tape to peek/reveal"
                else -> "Tool: ${tool.label}"
            }
            setStatus(hint)
        }
    }

    private fun rebuildFloatingColorPill() {
        floatingColorPill.removeAllViews()
        if (readingMode || canvasView.activeTool == DrawingTool.ERASER || canvasView.activeTool == DrawingTool.LASSO) {
            floatingColorPill.visibility = View.GONE
            return
        }
        floatingColorPill.visibility = View.VISIBLE

        val colors: MutableList<Int>
        val selectedColor: Int
        when (canvasView.activeTool) {
            DrawingTool.HIGHLIGHTER -> { colors = highlighterQuickColors; selectedColor = canvasView.activeHighlighterColor }
            DrawingTool.TAPE -> { colors = tapeQuickColors; selectedColor = canvasView.activeTapeColor }
            else -> { colors = penQuickColors; selectedColor = canvasView.activeColor }
        }

        for (col in colors) {
            val isSel = (col == selectedColor)
            val dot = View(this).apply {
                background = GradientDrawable().apply {
                    shape = GradientDrawable.OVAL
                    setColor(col)
                    setStroke(dp(if (isSel) 3 else 1), if (isSel) Color.WHITE else Color.argb(90, 255, 255, 255))
                }
                setOnClickListener {
                    when (canvasView.activeTool) {
                        DrawingTool.HIGHLIGHTER -> canvasView.activeHighlighterColor = col
                        DrawingTool.TAPE -> canvasView.activeTapeColor = col
                        else -> {
                            canvasView.activeColor = col
                            canvasView.activeStickyHex = NoteCodec.toHex(col)
                            if (canvasView.hasSelection()) canvasView.recolorSelection(col)
                        }
                    }
                    rebuildFloatingColorPill()
                    setStatus("Color: ${NoteCodec.toHex(col)}")
                }
            }
            floatingColorPill.addView(dot, LinearLayout.LayoutParams(dp(28), dp(28)).apply { bottomMargin = dp(8) })
        }

        // "+" Custom HEX Color button (matches Screenshots 2 & 3!)
        val plusBtn = TextView(this).apply {
            text = "+"
            gravity = Gravity.CENTER
            textSize = 16f
            setTextColor(Color.rgb(200, 206, 218))
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(Color.rgb(48, 52, 60))
            }
            setOnClickListener { showCustomHexColorDialog(colors) }
        }
        floatingColorPill.addView(plusBtn, LinearLayout.LayoutParams(dp(28), dp(28)).apply { bottomMargin = dp(8) })

        // Quick Thickness Preview Pill button (cycles thickness or opens slider)
        val thickBtn = TextView(this).apply {
            text = if (canvasView.activeTool == DrawingTool.HIGHLIGHTER || canvasView.activeTool == DrawingTool.TAPE) "●" else "━"
            gravity = Gravity.CENTER
            textSize = if (canvasView.strokeWidth > 6f) 16f else 12f
            setTextColor(Color.WHITE)
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(Color.rgb(58, 62, 72))
            }
            setOnClickListener { showStrokeSizeDialog() }
        }
        floatingColorPill.addView(thickBtn, LinearLayout.LayoutParams(dp(28), dp(28)))
    }

    private fun showCustomHexColorDialog(targetList: MutableList<Int>) {
        val et = EditText(this).apply { hint = "#2563EB"; setText("#2563EB") }
        AlertDialog.Builder(this).setTitle("Add Custom HEX Color").setView(et)
            .setPositiveButton("Apply") { _, _ ->
                val c = NoteCodec.parseHexColor(et.text.toString().trim())
                if (!targetList.contains(c)) {
                    if (targetList.size >= 5) targetList.removeAt(0)
                    targetList.add(c)
                }
                when (canvasView.activeTool) {
                    DrawingTool.HIGHLIGHTER -> canvasView.activeHighlighterColor = c
                    DrawingTool.TAPE -> canvasView.activeTapeColor = c
                    else -> canvasView.activeColor = c
                }
                rebuildFloatingColorPill()
                setStatus("Applied custom color ${NoteCodec.toHex(c)}")
            }.setNegativeButton("Cancel", null).show()
    }

    /// Screenshot 2 — Pen Precision Sheet (Ballpoint / Fountain / Fineliner / Pencil + Hold to Convert to Shape + Scribble to Erase)
    private fun showPenSettingsSheet() {
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(18), dp(14), dp(18), dp(12))
            setBackgroundColor(Color.rgb(34, 34, 34))
        }
        val tipRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER }
        val tipCards = mutableListOf<Pair<PenTip, Button>>()
        val icons = mapOf(PenTip.BALLPOINT to "🖊️", PenTip.FOUNTAIN to "✒️", PenTip.FELT_TIP to "🖋️", PenTip.PENCIL to "✏️")
        for (tip in PenTip.values()) {
            val isSel = (tip == canvasView.activePenTip)
            val b = Button(this).apply {
                text = "${icons[tip]}\n${tip.label}"
                isAllCaps = false; textSize = 12f; setTextColor(Color.WHITE)
                setPadding(dp(6), dp(10), dp(6), dp(10))
                background = GradientDrawable().apply {
                    cornerRadius = dp(14).toFloat()
                    setColor(if (isSel) Color.rgb(30, 88, 98) else Color.rgb(56, 56, 56))
                    setStroke(if (isSel) dp(2) else 1, if (isSel) Color.rgb(34, 211, 238) else Color.argb(60, 255, 255, 255))
                }
            }
            tipCards.add(tip to b)
            tipRow.addView(b, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(6) })
        }
        tipCards.forEach { (tip, btn) ->
            btn.setOnClickListener {
                canvasView.activePenTip = tip
                tipCards.forEach { (t, b) ->
                    val s = (t == tip)
                    (b.background as? GradientDrawable)?.apply {
                        setColor(if (s) Color.rgb(30, 88, 98) else Color.rgb(56, 56, 56))
                        setStroke(if (s) dp(2) else 1, if (s) Color.rgb(34, 211, 238) else Color.argb(60, 255, 255, 255))
                    }
                }
                setStatus("Pen tip: ${tip.label}")
            }
        }
        container.addView(tipRow, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { bottomMargin = dp(14) })

        container.addView(makeSwitchRow("Hold to Convert to Shape", canvasView.holdToConvertToShape) {
            canvasView.holdToConvertToShape = it
        })
        container.addView(makeSwitchRow("Scribble to Erase", canvasView.scribbleToErase) {
            canvasView.scribbleToErase = it
        })

        AlertDialog.Builder(this).setTitle("Pen").setView(container).setPositiveButton("Done", null).show()
    }

    /// Screenshot 3 — Highlighter Precision Sheet (Chisel / Round + Hold to Convert to Shape + Draw straight lines)
    private fun showHighlighterSettingsSheet() {
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(18), dp(14), dp(18), dp(12))
            setBackgroundColor(Color.rgb(34, 34, 34))
        }
        val tipRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER }
        val cards = mutableListOf<Pair<HighlighterTip, Button>>()
        for (tip in HighlighterTip.values()) {
            val isSel = (tip == canvasView.activeHighlighterTip)
            val icon = if (tip == HighlighterTip.CHISEL) "📐" else "🖍️"
            val b = Button(this).apply {
                text = "$icon\n${tip.label.uppercase()}"
                isAllCaps = false; textSize = 13f; setTextColor(Color.WHITE)
                setPadding(dp(12), dp(14), dp(12), dp(14))
                background = GradientDrawable().apply {
                    cornerRadius = dp(14).toFloat()
                    setColor(if (isSel) Color.rgb(30, 88, 98) else Color.rgb(56, 56, 56))
                    setStroke(if (isSel) dp(2) else 1, if (isSel) Color.rgb(34, 211, 238) else Color.argb(60, 255, 255, 255))
                }
            }
            cards.add(tip to b)
            tipRow.addView(b, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(10) })
        }
        cards.forEach { (tip, btn) ->
            btn.setOnClickListener {
                canvasView.activeHighlighterTip = tip
                cards.forEach { (t, b) ->
                    val s = (t == tip)
                    (b.background as? GradientDrawable)?.apply {
                        setColor(if (s) Color.rgb(30, 88, 98) else Color.rgb(56, 56, 56))
                        setStroke(if (s) dp(2) else 1, if (s) Color.rgb(34, 211, 238) else Color.argb(60, 255, 255, 255))
                    }
                }
                setStatus("Highlighter tip: ${tip.label}")
            }
        }
        container.addView(tipRow, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { bottomMargin = dp(14) })

        container.addView(makeSwitchRow("Hold to Convert to Shape", canvasView.holdToConvertToShape) {
            canvasView.holdToConvertToShape = it
        })
        container.addView(makeSwitchRow("Draw straight lines", canvasView.highlighterStraightLines) {
            canvasView.highlighterStraightLines = it
        })

        AlertDialog.Builder(this).setTitle("Highlighter").setView(container).setPositiveButton("Done", null).show()
    }

    /// Screenshot 1 — Eraser Precision Sheet (S/M/L/AUTO + Erase Entire Stroke + Auto Select Previous Tool + SELECTIVE ERASE + Clear Page)
    private fun showEraserSettingsSheet() {
        var dlg: AlertDialog? = null
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(18), dp(14), dp(18), dp(12))
            setBackgroundColor(Color.rgb(34, 34, 34))
        }

        // 4 Circular Eraser Sizes: S, M, L, AUTO
        val sizeRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER }
        val sizeBtns = mutableListOf<Pair<EraserSize, Button>>()
        for (sz in EraserSize.values()) {
            val isSel = (sz == canvasView.eraserSize)
            val dim = when (sz) { EraserSize.SMALL -> dp(32); EraserSize.MEDIUM -> dp(42); EraserSize.LARGE -> dp(52); EraserSize.AUTO -> dp(56) }
            val b = Button(this).apply {
                text = sz.label; isAllCaps = false; textSize = if (sz == EraserSize.AUTO) 11f else 12f
                setTextColor(if (isSel) Color.BLACK else Color.WHITE)
                setPadding(0, 0, 0, 0)
                background = GradientDrawable().apply {
                    shape = GradientDrawable.OVAL
                    setColor(if (isSel) Color.WHITE else Color.rgb(64, 64, 64))
                    setStroke(dp(2), if (isSel) Color.rgb(34, 211, 238) else Color.TRANSPARENT)
                }
            }
            sizeBtns.add(sz to b)
            sizeRow.addView(b, LinearLayout.LayoutParams(dim, dim).apply { marginEnd = dp(14) })
        }
        sizeBtns.forEach { (sz, btn) ->
            btn.setOnClickListener {
                canvasView.eraserSize = sz
                sizeBtns.forEach { (s, b) ->
                    val sel = (s == sz)
                    b.setTextColor(if (sel) Color.BLACK else Color.WHITE)
                    (b.background as? GradientDrawable)?.apply {
                        setColor(if (sel) Color.WHITE else Color.rgb(64, 64, 64))
                        setStroke(dp(2), if (sel) Color.rgb(34, 211, 238) else Color.TRANSPARENT)
                    }
                }
                setStatus("Eraser size: ${sz.label}")
            }
        }
        container.addView(sizeRow, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply { bottomMargin = dp(14) })

        container.addView(makeSwitchRow("Erase Entire Stroke", canvasView.eraseEntireStroke) {
            canvasView.eraseEntireStroke = it
        })
        container.addView(makeSwitchRow("Auto Select Previous Tool", canvasView.autoSelectPreviousTool) {
            canvasView.autoSelectPreviousTool = it
        })

        // SELECTIVE ERASE section header (exact cyan label from Screenshot 1!)
        container.addView(TextView(this).apply {
            text = "SELECTIVE ERASE"
            textSize = 11.5f; setTypeface(null, Typeface.BOLD)
            setTextColor(Color.rgb(34, 211, 238))
            setPadding(0, dp(12), 0, dp(6))
        })

        lateinit var hiSwitch: Switch
        lateinit var penSwitch: Switch
        lateinit var tapeSwitch: Switch

        hiSwitch = Switch(this).apply { isChecked = canvasView.eraserFilter == EraserFilter.HIGHLIGHTER_ONLY }
        penSwitch = Switch(this).apply { isChecked = canvasView.eraserFilter == EraserFilter.PENCIL_ONLY }
        tapeSwitch = Switch(this).apply { isChecked = canvasView.eraserFilter == EraserFilter.TAPE_ONLY }

        hiSwitch.setOnCheckedChangeListener { _, checked ->
            if (checked) {
                penSwitch.isChecked = false; tapeSwitch.isChecked = false
                canvasView.eraserFilter = EraserFilter.HIGHLIGHTER_ONLY
            } else if (!penSwitch.isChecked && !tapeSwitch.isChecked) {
                canvasView.eraserFilter = EraserFilter.ALL
            }
            setStatus("Eraser: ${canvasView.eraserFilter.label}")
        }
        penSwitch.setOnCheckedChangeListener { _, checked ->
            if (checked) {
                hiSwitch.isChecked = false; tapeSwitch.isChecked = false
                canvasView.eraserFilter = EraserFilter.PENCIL_ONLY
            } else if (!hiSwitch.isChecked && !tapeSwitch.isChecked) {
                canvasView.eraserFilter = EraserFilter.ALL
            }
            setStatus("Eraser: ${canvasView.eraserFilter.label}")
        }
        tapeSwitch.setOnCheckedChangeListener { _, checked ->
            if (checked) {
                hiSwitch.isChecked = false; penSwitch.isChecked = false
                canvasView.eraserFilter = EraserFilter.TAPE_ONLY
            } else if (!hiSwitch.isChecked && !penSwitch.isChecked) {
                canvasView.eraserFilter = EraserFilter.ALL
            }
            setStatus("Eraser: ${canvasView.eraserFilter.label}")
        }

        container.addView(wrapSwitch("Erase Highlighter Only", hiSwitch))
        container.addView(wrapSwitch("Erase Pencil Only", penSwitch))
        container.addView(wrapSwitch("Erase Tape Only", tapeSwitch))

        // Red "Clear Page" button (exact match to Screenshot 1!)
        val clearBtn = Button(this).apply {
            text = "Clear Page"
            isAllCaps = false; textSize = 14f
            setTextColor(Color.rgb(239, 68, 68))
            setBackgroundColor(Color.TRANSPARENT)
            gravity = Gravity.START or Gravity.CENTER_VERTICAL
            setPadding(0, dp(12), 0, dp(4))
            setOnClickListener {
                dlg?.dismiss()
                AlertDialog.Builder(this@MainActivity)
                    .setTitle("Clear Current Page?")
                    .setMessage("Removes all unlocked strokes, highlighters, tape, and shapes on this page (Undo still works).")
                    .setPositiveButton("Clear Page") { _, _ -> canvasView.clearPageUnlocked() }
                    .setNegativeButton("Cancel", null)
                    .show()
            }
        }
        container.addView(clearBtn)

        dlg = AlertDialog.Builder(this).setTitle("Eraser").setView(container).setPositiveButton("Done", null).show()
    }

    private fun makeSwitchRow(label: String, initial: Boolean, onChanged: (Boolean) -> Unit): View {
        val sw = Switch(this).apply {
            isChecked = initial
            setOnCheckedChangeListener { _, checked -> onChanged(checked) }
        }
        return wrapSwitch(label, sw)
    }

    private fun wrapSwitch(label: String, sw: Switch): View {
        return LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(6), 0, dp(6))
            addView(TextView(this@MainActivity).apply {
                text = label; setTextColor(Color.WHITE); textSize = 14f
            }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
            addView(sw)
        }
    }

    private fun toggleRuler() {
        canvasView.rulerVisible = !canvasView.rulerVisible
        rulerMiniBar.visibility = if (canvasView.rulerVisible) View.VISIBLE else View.GONE
        setBtnAccent(rulerBtn, canvasView.rulerVisible)
        setStatus(if (canvasView.rulerVisible) "📏 Translucent Ruler ON — drag to move, 2-finger twist to rotate, draw along edge to snap!" else "📏 Ruler hidden")
    }

    /// Page Grid Overview (Top Bar ⊞ icon in Screenshots 1–4)
    private fun showPageGridDialog() {
        val nb = currentNotebook ?: return
        var dlg: AlertDialog? = null
        val scroll = ScrollView(this)
        val grid = GridLayout(this).apply {
            columnCount = 3
            setPadding(dp(12), dp(12), dp(12), dp(12))
        }
        nb.pages.forEachIndexed { idx, pg ->
            val card = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_HORIZONTAL
                setPadding(dp(8), dp(8), dp(8), dp(8))
                background = GradientDrawable().apply {
                    cornerRadius = dp(10).toFloat()
                    setColor(if (idx == activePageIndex) Color.rgb(30, 88, 98) else Color.rgb(42, 46, 56))
                    setStroke(if (idx == activePageIndex) dp(2) else 1, if (idx == activePageIndex) Color.rgb(34, 211, 238) else Color.argb(60, 255, 255, 255))
                }
                setOnClickListener {
                    activePageIndex = idx
                    undoStack.clear(); redoStack.clear()
                    displayCurrentPage()
                    dlg?.dismiss()
                }
            }
            val thumb = PageRenderer.renderOffscreenCache(pg, 0.22f, store, SelectionState())
            val iv = ImageView(this).apply {
                scaleType = ImageView.ScaleType.FIT_CENTER
                if (thumb != null) setImageBitmap(thumb) else setBackgroundColor(pg.template.bgColor)
            }
            card.addView(iv, LinearLayout.LayoutParams(dp(92), dp(124)))
            card.addView(TextView(this).apply {
                text = "Page ${idx + 1}"
                setTextColor(Color.WHITE); textSize = 12f
                setPadding(0, dp(4), 0, 0)
            })
            grid.addView(card, GridLayout.LayoutParams().apply { setMargins(dp(6), dp(6), dp(6), dp(6)) })
        }
        scroll.addView(grid)
        dlg = AlertDialog.Builder(this)
            .setTitle("${nb.title} — Pages (${nb.pages.size})")
            .setView(scroll)
            .setPositiveButton("+ Add Page") { _, _ -> addNewPage() }
            .setNeutralButton("Duplicate Current") { _, _ ->
                nb.pages.add(activePageIndex + 1, nb.pages[activePageIndex].deepCopy())
                activePageIndex++
                store.save(nb); displayCurrentPage()
                setStatus("Duplicated Page $activePageIndex")
            }
            .setNegativeButton("Close", null)
            .show()
    }

    private fun setBtnAccent(b: Button, active: Boolean) {
        (b.background as? GradientDrawable)?.setColor(if (active) Color.rgb(14, 165, 233) else Color.rgb(40, 44, 52))
    }

    private fun updateToolHighlights() {
        for ((t, b) in toolButtons) setBtnAccent(b, t == canvasView.activeTool)
        for ((t, b) in dockToolButtons) setBtnAccent(b, t == canvasView.activeTool)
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
                notebookListLayout.addView(makeSidebarRow(hit.notebook.title, hit.snippet, Color.rgb(14, 165, 233), false) {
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
            orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(8), dp(8), dp(8))
            background = GradientDrawable().apply {
                cornerRadius = dp(8).toFloat()
                setColor(if (selected) Color.argb(65, 14, 165, 233) else Color.TRANSPARENT)
            }
            setOnClickListener { onClick() }
        }
        val dot = View(this).apply { background = GradientDrawable().apply { shape = GradientDrawable.OVAL; setColor(dotColor) } }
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
        if (!readingMode && !dockVisible) dockVisible = true
        floatingBottomDock.visibility = if (readingMode || !dockVisible) View.GONE else View.VISIBLE
        rebuildFloatingColorPill()
        readBtn.text = if (readingMode) "✏️ Edit" else "⊘ Read"
        setBtnAccent(readBtn, readingMode)
        setStatus(if (readingMode) "📖 Reading Mode ON — drag to pan, tap Study Tape to peek answers" else "✏️ Editing Mode restored")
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

    private fun showStrokeSizeDialog() {
        val sizes = arrayOf("Fine (1.8px)", "Medium (3.2px)", "Bold (5.5px)", "Marker (9.0px)", "Wide (14.0px)")
        val vals = floatArrayOf(1.8f, 3.2f, 5.5f, 9.0f, 14.0f)
        val hiVals = floatArrayOf(12f, 18f, 24f, 32f, 42f)
        AlertDialog.Builder(this).setTitle("Stroke / Highlighter Thickness").setItems(sizes) { _, w ->
            canvasView.strokeWidth = vals[w]
            canvasView.highlighterWidth = hiVals[w]
            rebuildFloatingColorPill()
            setStatus("Thickness: ${sizes[w]}")
        }.show()
    }

    private fun showLayersDialog() {
        val nb = currentNotebook ?: return
        val pg = nb.pages[activePageIndex]
        pg.ensureLayers()
        val items = pg.layers.map { l ->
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
        setStatus("Imported PDF ($count pages) — draw, highlight straight lines, tape & use Ruler!")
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
