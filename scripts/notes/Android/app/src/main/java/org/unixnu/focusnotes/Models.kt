// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 (Android Tablet) — Data Models, Custom HEX Folder Colors & Auto-Backup Store.

package org.unixnu.focusnotes

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Color
import android.graphics.RectF
import android.graphics.pdf.PdfRenderer
import android.net.Uri
import android.os.Environment
import android.os.ParcelFileDescriptor
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.util.UUID
import kotlin.math.max
import kotlin.math.min

enum class PaperTemplate(val label: String, val defaultW: Float = 794f, val defaultH: Float = 1123f) {
    BLANK("Blank"),
    RULED("Ruled"),
    COLLEGE_RULED("College Ruled"),
    DOT_GRID("Dot Grid"),
    SQUARE_GRID("Square Grid"),
    CORNELL("Cornell Notes"),
    DAILY_PLANNER("Daily Planner"),
    WHITEBOARD("Whiteboard (Wide)", 2400f, 1600f),
    WARM_CREAM("Warm Cream"),
    DARK_BOARD("Dark Board");

    val bgColor: Int
        get() = when (this) {
            WARM_CREAM -> Color.rgb(252, 246, 230)
            DARK_BOARD -> Color.rgb(28, 33, 41)
            WHITEBOARD -> Color.rgb(251, 253, 254)
            else -> Color.rgb(254, 254, 252)
        }

    val lineColor: Int
        get() = when (this) {
            DARK_BOARD -> Color.argb(38, 255, 255, 255)
            WARM_CREAM -> Color.argb(78, 158, 143, 112)
            WHITEBOARD -> Color.argb(42, 102, 122, 148)
            else -> Color.argb(62, 76, 122, 199)
        }

    val marginColor: Int
        get() = when (this) {
            DARK_BOARD -> Color.argb(88, 242, 115, 115)
            else -> Color.argb(96, 224, 82, 92)
        }

    companion object {
        fun fromLabel(s: String): PaperTemplate = values().firstOrNull { it.label == s || it.name == s } ?: RULED
    }
}

enum class DrawingTool(val icon: String, val label: String) {
    PEN("🖊️", "Pen"),
    HIGHLIGHTER("🖍️", "Highlight"),
    TAPE("🩹", "Tape"),
    ERASER("🧽", "Eraser"),
    SHAPE("📐", "Diagram"),
    LASSO("🪢", "Lasso"),
    TEXT_BOX("T", "Text"),
    STICKY("📝", "Sticky"),
    LASER("🔴", "Laser")
}

enum class PenTip(val label: String, val toolKind: String) {
    BALLPOINT("Ballpoint", "ballpoint"),
    FOUNTAIN("Fountain", "fountain"),
    FELT_TIP("Fineliner", "felttip"),
    PENCIL("Pencil", "pencil")
}

enum class HighlighterTip(val label: String) {
    CHISEL("Chisel"),
    ROUND("Round")
}

enum class EraserSize(val label: String, val radius: Float) {
    SMALL("S", 10f),
    MEDIUM("M", 20f),
    LARGE("L", 34f),
    AUTO("AUTO", 18f)
}

enum class EraserFilter(val label: String) {
    ALL("Erase All"),
    HIGHLIGHTER_ONLY("Erase Highlighter Only"),
    PENCIL_ONLY("Erase Pencil Only"),
    TAPE_ONLY("Erase Tape Only"),
    INK_ONLY("Erase Pen Ink Only"),
    SHAPES_ONLY("Erase Shapes Only")
}

enum class ShapeKind(val label: String) {
    LINE("Line"),
    ARROW("Arrow"),
    RECT("Rect"),
    CARD("Card"),
    DIAMOND("Diamond"),
    CIRCLE("Circle"),
    TRIANGLE("Triangle");

    companion object {
        fun fromLabel(s: String): ShapeKind = values().firstOrNull { it.label == s || it.name == s } ?: CARD
    }
}

data class NoteLayer(
    val id: String = UUID.randomUUID().toString(),
    var name: String = "Layer 1",
    var isVisible: Boolean = true,
    var isLocked: Boolean = false
)

data class InkPoint(var x: Float, var y: Float, var pressure: Float = 0.6f)

data class InkStroke(
    val id: String = UUID.randomUUID().toString(),
    var layerID: String? = null,
    var toolKind: String = "fountain", // "ballpoint", "fountain", "felttip", "pencil", "highlighter", "highlighter_round", "tape"
    var colorInt: Int = Color.rgb(24, 30, 44),
    var width: Float = 3.2f,
    val points: MutableList<InkPoint> = mutableListOf(),
    var locked: Boolean = false,
    var revealed: Boolean = false, // Used by Study Tape: tap to peek/reveal underlying answer!
    var audioOffsetSec: Double? = null
) {
    fun boundingBox(): RectF {
        if (points.isEmpty()) return RectF()
        var minX = points[0].x; var maxX = points[0].x
        var minY = points[0].y; var maxY = points[0].y
        for (p in points) {
            if (p.x < minX) minX = p.x
            if (p.x > maxX) maxX = p.x
            if (p.y < minY) minY = p.y
            if (p.y > maxY) maxY = p.y
        }
        val pad = max(6f, width)
        return RectF(minX - pad, minY - pad, maxX + pad, maxY + pad)
    }
}

data class NoteShape(
    val id: String = UUID.randomUUID().toString(),
    var layerID: String? = null,
    var kind: ShapeKind = ShapeKind.CARD,
    var colorInt: Int = Color.rgb(37, 99, 235),
    var width: Float = 2.6f,
    var x1: Float,
    var y1: Float,
    var x2: Float,
    var y2: Float,
    var rotationDeg: Float = 0f,
    var locked: Boolean = false,
    var label: String? = null
) {
    fun boundingBox(): RectF {
        val pad = max(8f, width)
        return RectF(min(x1, x2) - pad, min(y1, y2) - pad, max(x1, x2) + pad, max(y1, y2) + pad)
    }
}

data class NoteTextBox(
    val id: String = UUID.randomUUID().toString(),
    var layerID: String? = null,
    var text: String = "",
    var colorInt: Int = Color.rgb(24, 30, 44),
    var fontSize: Float = 16f,
    var x: Float,
    var y: Float,
    var width: Float = 280f,
    var height: Float = 110f,
    var rotationDeg: Float = 0f,
    var locked: Boolean = false
) {
    fun frame(): RectF = RectF(x, y, x + width, y + height)
}

data class NoteSticky(
    val id: String = UUID.randomUUID().toString(),
    var layerID: String? = null,
    var text: String = "• ",
    var bgHex: String = "#FEF08A",
    var x: Float,
    var y: Float,
    var width: Float = 190f,
    var height: Float = 155f,
    var rotationDeg: Float = -1.5f,
    var locked: Boolean = false
) {
    fun frame(): RectF = RectF(x, y, x + width, y + height)
}

data class NoteTable(
    val id: String = UUID.randomUUID().toString(),
    var layerID: String? = null,
    var rows: Int = 3,
    var cols: Int = 3,
    val cells: MutableList<MutableList<String>> = mutableListOf(),
    var x: Float = 84f,
    var y: Float = 140f,
    var width: Float = 520f,
    var height: Float = 140f,
    var locked: Boolean = false
) {
    fun frame(): RectF = RectF(x, y, x + width, y + height)
}

data class NoteImageItem(
    val id: String = UUID.randomUUID().toString(),
    var layerID: String? = null,
    var filename: String,
    var x: Float,
    var y: Float,
    var width: Float,
    var height: Float,
    var rotationDeg: Float = 0f,
    var locked: Boolean = false
) {
    fun frame(): RectF = RectF(x, y, x + width, y + height)
}

data class AudioClip(
    val id: String = UUID.randomUUID().toString(),
    var filename: String,
    var durationSec: Double,
    var transcript: String? = null,
    var summary: String? = null
)

data class NotePage(
    val id: String = UUID.randomUUID().toString(),
    var width: Float = 794f,
    var height: Float = 1123f,
    var template: PaperTemplate = PaperTemplate.RULED,
    var pdfFilename: String? = null,
    var pdfPageIndex: Int? = null,
    val layers: MutableList<NoteLayer> = mutableListOf(NoteLayer()),
    val strokes: MutableList<InkStroke> = mutableListOf(),
    val shapes: MutableList<NoteShape> = mutableListOf(),
    val textBoxes: MutableList<NoteTextBox> = mutableListOf(),
    val stickies: MutableList<NoteSticky> = mutableListOf(),
    val tables: MutableList<NoteTable> = mutableListOf(),
    val images: MutableList<NoteImageItem> = mutableListOf(),
    val audioClips: MutableList<AudioClip> = mutableListOf()
) {
    fun ensureLayers(): String {
        if (layers.isEmpty()) layers.add(NoteLayer())
        return layers[0].id
    }

    fun isLayerVisible(layerID: String?): Boolean {
        if (layers.isEmpty()) return true
        val target = layerID?.let { id -> layers.firstOrNull { it.id == id } } ?: layers[0]
        return target.isVisible
    }

    fun isLayerLocked(layerID: String?): Boolean {
        if (layers.isEmpty()) return false
        val target = layerID?.let { id -> layers.firstOrNull { it.id == id } } ?: layers[0]
        return target.isLocked
    }

    fun deepCopy(): NotePage = NoteCodec.pageFromJson(NoteCodec.pageToJson(this))

    companion object {
        fun blank(tpl: PaperTemplate = PaperTemplate.RULED): NotePage =
            NotePage(width = tpl.defaultW, height = tpl.defaultH, template = tpl)
    }
}

data class Notebook(
    val id: String = UUID.randomUUID().toString(),
    var title: String,
    var folder: String = "My Notebooks",
    var coverHex: String = "#2563EB",
    var defaultTemplate: PaperTemplate = PaperTemplate.RULED,
    var updatedAtMs: Long = System.currentTimeMillis(),
    val pages: MutableList<NotePage> = mutableListOf(NotePage.blank())
)

// MARK: - JSON Codec & Storage + Battery-Saving Auto-Backup

object NoteCodec {
    fun parseHexColor(hex: String, fallback: Int = Color.rgb(37, 99, 235)): Int =
        try { Color.parseColor(if (hex.startsWith("#")) hex else "#$hex") } catch (_: Throwable) { fallback }

    fun toHex(colorInt: Int): String =
        String.format("#%02X%02X%02X", Color.red(colorInt), Color.green(colorInt), Color.blue(colorInt))

    fun notebookToJson(nb: Notebook): JSONObject = JSONObject().apply {
        put("id", nb.id)
        put("title", nb.title)
        put("folder", nb.folder)
        put("coverHex", nb.coverHex)
        put("defaultTemplate", nb.defaultTemplate.label)
        put("updatedAtMs", nb.updatedAtMs)
        put("pages", JSONArray().apply { nb.pages.forEach { put(pageToJson(it)) } })
    }

    fun notebookFromJson(obj: JSONObject): Notebook {
        val pagesArr = obj.optJSONArray("pages")
        val pages = mutableListOf<NotePage>()
        if (pagesArr != null) {
            for (i in 0 until pagesArr.length()) pages.add(pageFromJson(pagesArr.getJSONObject(i)))
        }
        if (pages.isEmpty()) pages.add(NotePage.blank())
        return Notebook(
            id = obj.optString("id", UUID.randomUUID().toString()),
            title = obj.optString("title", "Untitled"),
            folder = obj.optString("folder", "My Notebooks"),
            coverHex = obj.optString("coverHex", "#2563EB"),
            defaultTemplate = PaperTemplate.fromLabel(obj.optString("defaultTemplate", "Ruled")),
            updatedAtMs = obj.optLong("updatedAtMs", System.currentTimeMillis()),
            pages = pages
        )
    }

    fun pageToJson(pg: NotePage): JSONObject = JSONObject().apply {
        put("id", pg.id)
        put("width", pg.width.toDouble())
        put("height", pg.height.toDouble())
        put("template", pg.template.label)
        if (pg.pdfFilename != null) put("pdfFilename", pg.pdfFilename)
        if (pg.pdfPageIndex != null) put("pdfPageIndex", pg.pdfPageIndex)

        put("layers", JSONArray().apply {
            pg.layers.forEach { l ->
                put(JSONObject().put("id", l.id).put("name", l.name).put("isVisible", l.isVisible).put("isLocked", l.isLocked))
            }
        })
        put("strokes", JSONArray().apply {
            pg.strokes.forEach { s ->
                put(JSONObject().apply {
                    put("id", s.id)
                    if (s.layerID != null) put("layerID", s.layerID)
                    put("toolKind", s.toolKind)
                    put("colorInt", s.colorInt)
                    put("width", s.width.toDouble())
                    put("locked", s.locked)
                    if (s.revealed) put("revealed", true)
                    if (s.audioOffsetSec != null) put("audioOffsetSec", s.audioOffsetSec)
                    put("pts", JSONArray().apply {
                        s.points.forEach { p ->
                            put(JSONArray().put(p.x.toDouble()).put(p.y.toDouble()).put(p.pressure.toDouble()))
                        }
                    })
                })
            }
        })
        put("shapes", JSONArray().apply {
            pg.shapes.forEach { sh ->
                put(JSONObject().apply {
                    put("id", sh.id)
                    if (sh.layerID != null) put("layerID", sh.layerID)
                    put("kind", sh.kind.label)
                    put("colorInt", sh.colorInt)
                    put("width", sh.width.toDouble())
                    put("x1", sh.x1.toDouble()); put("y1", sh.y1.toDouble())
                    put("x2", sh.x2.toDouble()); put("y2", sh.y2.toDouble())
                    put("rot", sh.rotationDeg.toDouble()); put("locked", sh.locked)
                    if (sh.label != null) put("label", sh.label)
                })
            }
        })
        put("textBoxes", JSONArray().apply {
            pg.textBoxes.forEach { t ->
                put(JSONObject().apply {
                    put("id", t.id)
                    if (t.layerID != null) put("layerID", t.layerID)
                    put("text", t.text); put("colorInt", t.colorInt); put("fontSize", t.fontSize.toDouble())
                    put("x", t.x.toDouble()); put("y", t.y.toDouble())
                    put("w", t.width.toDouble()); put("h", t.height.toDouble())
                    put("rot", t.rotationDeg.toDouble()); put("locked", t.locked)
                })
            }
        })
        put("stickies", JSONArray().apply {
            pg.stickies.forEach { st ->
                put(JSONObject().apply {
                    put("id", st.id)
                    if (st.layerID != null) put("layerID", st.layerID)
                    put("text", st.text); put("bgHex", st.bgHex)
                    put("x", st.x.toDouble()); put("y", st.y.toDouble())
                    put("w", st.width.toDouble()); put("h", st.height.toDouble())
                    put("rot", st.rotationDeg.toDouble()); put("locked", st.locked)
                })
            }
        })
        put("tables", JSONArray().apply {
            pg.tables.forEach { tb ->
                put(JSONObject().apply {
                    put("id", tb.id)
                    if (tb.layerID != null) put("layerID", tb.layerID)
                    put("rows", tb.rows); put("cols", tb.cols)
                    put("x", tb.x.toDouble()); put("y", tb.y.toDouble())
                    put("w", tb.width.toDouble()); put("h", tb.height.toDouble())
                    put("locked", tb.locked)
                    put("cells", JSONArray().apply {
                        tb.cells.forEach { row -> put(JSONArray().apply { row.forEach { put(it) } }) }
                    })
                })
            }
        })
        put("images", JSONArray().apply {
            pg.images.forEach { im ->
                put(JSONObject().apply {
                    put("id", im.id)
                    if (im.layerID != null) put("layerID", im.layerID)
                    put("filename", im.filename)
                    put("x", im.x.toDouble()); put("y", im.y.toDouble())
                    put("w", im.width.toDouble()); put("h", im.height.toDouble())
                    put("rot", im.rotationDeg.toDouble()); put("locked", im.locked)
                })
            }
        })
        put("audioClips", JSONArray().apply {
            pg.audioClips.forEach { c ->
                put(JSONObject().apply {
                    put("id", c.id); put("filename", c.filename); put("dur", c.durationSec)
                    if (c.transcript != null) put("transcript", c.transcript)
                    if (c.summary != null) put("summary", c.summary)
                })
            }
        })
    }

    fun pageFromJson(obj: JSONObject): NotePage {
        val pg = NotePage(
            id = obj.optString("id", UUID.randomUUID().toString()),
            width = obj.optDouble("width", 794.0).toFloat(),
            height = obj.optDouble("height", 1123.0).toFloat(),
            template = PaperTemplate.fromLabel(obj.optString("template", "Ruled")),
            pdfFilename = if (obj.has("pdfFilename")) obj.optString("pdfFilename") else null,
            pdfPageIndex = if (obj.has("pdfPageIndex")) obj.optInt("pdfPageIndex") else null,
            layers = mutableListOf()
        )
        obj.optJSONArray("layers")?.let { arr ->
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                pg.layers.add(NoteLayer(o.optString("id"), o.optString("name", "Layer ${i + 1}"), o.optBoolean("isVisible", true), o.optBoolean("isLocked", false)))
            }
        }
        if (pg.layers.isEmpty()) pg.layers.add(NoteLayer())

        obj.optJSONArray("strokes")?.let { arr ->
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                val pts = mutableListOf<InkPoint>()
                o.optJSONArray("pts")?.let { pa ->
                    for (j in 0 until pa.length()) {
                        val p = pa.getJSONArray(j)
                        pts.add(InkPoint(p.getDouble(0).toFloat(), p.getDouble(1).toFloat(), p.optDouble(2, 0.6).toFloat()))
                    }
                }
                pg.strokes.add(InkStroke(
                    id = o.optString("id"),
                    layerID = if (o.has("layerID")) o.optString("layerID") else null,
                    toolKind = o.optString("toolKind", "fountain"),
                    colorInt = o.optInt("colorInt", Color.BLACK),
                    width = o.optDouble("width", 3.2).toFloat(),
                    points = pts,
                    locked = o.optBoolean("locked", false),
                    revealed = o.optBoolean("revealed", false),
                    audioOffsetSec = if (o.has("audioOffsetSec")) o.optDouble("audioOffsetSec") else null
                ))
            }
        }
        obj.optJSONArray("shapes")?.let { arr ->
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                pg.shapes.add(NoteShape(
                    id = o.optString("id"),
                    layerID = if (o.has("layerID")) o.optString("layerID") else null,
                    kind = ShapeKind.fromLabel(o.optString("kind", "Card")),
                    colorInt = o.optInt("colorInt", Color.BLUE),
                    width = o.optDouble("width", 2.6).toFloat(),
                    x1 = o.optDouble("x1").toFloat(), y1 = o.optDouble("y1").toFloat(),
                    x2 = o.optDouble("x2").toFloat(), y2 = o.optDouble("y2").toFloat(),
                    rotationDeg = o.optDouble("rot", 0.0).toFloat(),
                    locked = o.optBoolean("locked", false),
                    label = if (o.has("label")) o.optString("label") else null
                ))
            }
        }
        obj.optJSONArray("textBoxes")?.let { arr ->
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                pg.textBoxes.add(NoteTextBox(
                    id = o.optString("id"),
                    layerID = if (o.has("layerID")) o.optString("layerID") else null,
                    text = o.optString("text", ""),
                    colorInt = o.optInt("colorInt", Color.BLACK),
                    fontSize = o.optDouble("fontSize", 16.0).toFloat(),
                    x = o.optDouble("x").toFloat(), y = o.optDouble("y").toFloat(),
                    width = o.optDouble("w", 280.0).toFloat(), height = o.optDouble("h", 110.0).toFloat(),
                    rotationDeg = o.optDouble("rot", 0.0).toFloat(),
                    locked = o.optBoolean("locked", false)
                ))
            }
        }
        obj.optJSONArray("stickies")?.let { arr ->
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                pg.stickies.add(NoteSticky(
                    id = o.optString("id"),
                    layerID = if (o.has("layerID")) o.optString("layerID") else null,
                    text = o.optString("text", ""),
                    bgHex = o.optString("bgHex", "#FEF08A"),
                    x = o.optDouble("x").toFloat(), y = o.optDouble("y").toFloat(),
                    width = o.optDouble("w", 190.0).toFloat(), height = o.optDouble("h", 155.0).toFloat(),
                    rotationDeg = o.optDouble("rot", -1.5).toFloat(),
                    locked = o.optBoolean("locked", false)
                ))
            }
        }
        obj.optJSONArray("tables")?.let { arr ->
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                val rows = mutableListOf<MutableList<String>>()
                o.optJSONArray("cells")?.let { ca ->
                    for (r in 0 until ca.length()) {
                        val ra = ca.getJSONArray(r)
                        val rowList = mutableListOf<String>()
                        for (c in 0 until ra.length()) rowList.add(ra.optString(c, ""))
                        rows.add(rowList)
                    }
                }
                pg.tables.add(NoteTable(
                    id = o.optString("id"),
                    layerID = if (o.has("layerID")) o.optString("layerID") else null,
                    rows = o.optInt("rows", max(1, rows.size)),
                    cols = o.optInt("cols", max(1, rows.firstOrNull()?.size ?: 3)),
                    cells = rows,
                    x = o.optDouble("x", 84.0).toFloat(), y = o.optDouble("y", 140.0).toFloat(),
                    width = o.optDouble("w", 520.0).toFloat(), height = o.optDouble("h", 140.0).toFloat(),
                    locked = o.optBoolean("locked", false)
                ))
            }
        }
        obj.optJSONArray("images")?.let { arr ->
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                pg.images.add(NoteImageItem(
                    id = o.optString("id"),
                    layerID = if (o.has("layerID")) o.optString("layerID") else null,
                    filename = o.optString("filename"),
                    x = o.optDouble("x").toFloat(), y = o.optDouble("y").toFloat(),
                    width = o.optDouble("w", 240.0).toFloat(), height = o.optDouble("h", 180.0).toFloat(),
                    rotationDeg = o.optDouble("rot", 0.0).toFloat(),
                    locked = o.optBoolean("locked", false)
                ))
            }
        }
        obj.optJSONArray("audioClips")?.let { arr ->
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                pg.audioClips.add(AudioClip(
                    id = o.optString("id"),
                    filename = o.optString("filename"),
                    durationSec = o.optDouble("dur", 1.0),
                    transcript = if (o.has("transcript")) o.optString("transcript") else null,
                    summary = if (o.has("summary")) o.optString("summary") else null
                ))
            }
        }
        return pg
    }
}

class NotesStore(private val context: Context) {
    val rootDir = File(context.getExternalFilesDir(null) ?: context.filesDir, "FocusNotes").apply { mkdirs() }
    val assetsDir = File(rootDir, "Assets").apply { mkdirs() }
    val backupsDir = File(context.getExternalFilesDir(Environment.DIRECTORY_DOCUMENTS) ?: rootDir, "FocusNotesBackups").apply { mkdirs() }
    private val prefs = context.getSharedPreferences("focus_notes_pro", Context.MODE_PRIVATE)

    val notebooks = mutableListOf<Notebook>()
    private val bitmapCache = mutableMapOf<String, Bitmap>()
    private val pdfBitmapCache = mutableMapOf<String, Bitmap>()
    private var lastBackupMs = 0L

    var backupIntervalMinutes: Int
        get() = prefs.getInt("backup_interval_min", 15)
        set(v) = prefs.edit().putInt("backup_interval_min", v).apply()

    init {
        loadAll()
        if (notebooks.isEmpty()) {
            createNotebook("Quick Notes", "My Notebooks", PaperTemplate.RULED, "#2563EB")
        }
    }

    fun loadAll() {
        notebooks.clear()
        rootDir.listFiles { f -> f.name.endsWith(".focusnote.json") }?.forEach { file ->
            try {
                notebooks.add(NoteCodec.notebookFromJson(JSONObject(file.readText())))
            } catch (_: Throwable) {}
        }
        notebooks.sortByDescending { it.updatedAtMs }
    }

    fun createNotebook(title: String, folder: String, template: PaperTemplate, coverHex: String): Notebook {
        val nb = Notebook(
            title = title,
            folder = folder,
            coverHex = coverHex,
            defaultTemplate = template,
            pages = mutableListOf(NotePage.blank(template))
        )
        notebooks.add(0, nb)
        save(nb)
        return nb
    }

    fun save(nb: Notebook) {
        nb.updatedAtMs = System.currentTimeMillis()
        val idx = notebooks.indexOfFirst { it.id == nb.id }
        if (idx >= 0) notebooks[idx] = nb else notebooks.add(0, nb)
        notebooks.sortByDescending { it.updatedAtMs }
        val json = NoteCodec.notebookToJson(nb).toString()
        File(rootDir, "${nb.id}.focusnote.json").writeText(json)
        maybeAutoBackup(nb, json)
    }

    private fun maybeAutoBackup(nb: Notebook, json: String) {
        val interval = backupIntervalMinutes
        if (interval <= 0) return
        val now = System.currentTimeMillis()
        if (now - lastBackupMs < interval * 60_000L) return
        lastBackupMs = now
        val safe = nb.title.replace(Regex("[^A-Za-z0-9._-]"), "_")
        File(backupsDir, "$safe-${nb.id.take(8)}.focusnote.json").writeText(json)
    }

    fun runBackupNow(): Int {
        var count = 0
        for (nb in notebooks) {
            val safe = nb.title.replace(Regex("[^A-Za-z0-9._-]"), "_")
            try {
                File(backupsDir, "$safe-${nb.id.take(8)}.focusnote.json").writeText(NoteCodec.notebookToJson(nb).toString())
                count++
            } catch (_: Throwable) {}
        }
        lastBackupMs = System.currentTimeMillis()
        return count
    }

    fun getFolderColor(folder: String, fallbackHex: String): Int {
        val defaults = mapOf("My Notebooks" to "#2563EB", "PDFs" to "#DC2626", "Meetings" to "#059669", "Planners" to "#D97706")
        val hex = prefs.getString("folder_color_$folder", defaults[folder] ?: fallbackHex) ?: fallbackHex
        return NoteCodec.parseHexColor(hex)
    }

    fun setFolderColor(folder: String, hex: String) {
        prefs.edit().putString("folder_color_$folder", hex).apply()
    }

    fun newAudioFile(): Pair<String, File> {
        val name = "rec-${UUID.randomUUID().toString().take(8)}.m4a"
        return name to File(assetsDir, name)
    }

    fun audioFile(name: String): File = File(assetsDir, name)

    fun importUriAsset(uri: Uri, ext: String): String? {
        val name = "${UUID.randomUUID()}.$ext"
        val dst = File(assetsDir, name)
        return try {
            context.contentResolver.openInputStream(uri)?.use { inp ->
                FileOutputStream(dst).use { out -> inp.copyTo(out) }
            }
            name
        } catch (_: Throwable) {
            null
        }
    }

    fun loadImage(filename: String): Bitmap? {
        bitmapCache[filename]?.let { return it }
        val f = File(assetsDir, filename)
        if (!f.exists()) return null
        val bmp = BitmapFactory.decodeFile(f.absolutePath) ?: return null
        bitmapCache[filename] = bmp
        return bmp
    }

    fun renderPdfPageBitmap(filename: String, pageIndex: Int, targetW: Int, targetH: Int): Bitmap? {
        val key = "$filename#$pageIndex"
        pdfBitmapCache[key]?.let { return it }
        val f = File(assetsDir, filename)
        if (!f.exists()) return null
        return try {
            val pfd = ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY)
            PdfRenderer(pfd).use { renderer ->
                if (pageIndex < 0 || pageIndex >= renderer.pageCount) return null
                renderer.openPage(pageIndex).use { page ->
                    val bmp = Bitmap.createBitmap(max(1, targetW), max(1, targetH), Bitmap.Config.ARGB_8888)
                    bmp.eraseColor(Color.WHITE)
                    page.render(bmp, null, null, PdfRenderer.Page.RENDER_MODE_FOR_DISPLAY)
                    if (pdfBitmapCache.size > 12) pdfBitmapCache.clear()
                    pdfBitmapCache[key] = bmp
                    bmp
                }
            }
        } catch (_: Throwable) {
            null
        }
    }

    fun getPdfPageCount(filename: String): Int {
        val f = File(assetsDir, filename)
        if (!f.exists()) return 0
        return try {
            val pfd = ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY)
            PdfRenderer(pfd).use { it.pageCount }
        } catch (_: Throwable) {
            0
        }
    }
}
