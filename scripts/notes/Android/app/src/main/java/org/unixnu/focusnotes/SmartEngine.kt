// SPDX-License-Identifier: BSD-2-Clause-Patent
// Focus Notes Pro 2.0 (Android Tablet) — Smart Ink Straighten/Smooth, Context Search,
// Offline Meeting Audio Recorder + Synchronized Stroke Replay, Calendar Sync, and AI Markdown Connector.

package org.unixnu.focusnotes

import android.content.Context
import android.graphics.Color
import android.media.MediaPlayer
import android.media.MediaRecorder
import android.os.Handler
import android.os.Looper
import android.provider.CalendarContract
import java.io.File
import java.text.SimpleDateFormat
import java.util.*
import kotlin.math.*

data class SearchHit(val notebook: Notebook, val pageIndex: Int, val snippet: String)

object SmartEngine {
    fun smoothStrokes(strokes: List<InkStroke>): List<InkStroke> = strokes.map { st ->
        if (st.points.size < 4) return@map st
        val out = mutableListOf(st.points.first())
        for (i in 0 until st.points.size - 1) {
            val a = st.points[i]; val b = st.points[i + 1]
            out.add(InkPoint(a.x * 0.75f + b.x * 0.25f, a.y * 0.75f + b.y * 0.25f, a.pressure * 0.75f + b.pressure * 0.25f))
            out.add(InkPoint(a.x * 0.25f + b.x * 0.75f, a.y * 0.25f + b.y * 0.75f, a.pressure * 0.25f + b.pressure * 0.75f))
        }
        out.add(st.points.last())
        val finalPts = if (out.size > 120) {
            val thinned = mutableListOf(out.first())
            var idx = 2
            while (idx < out.size - 1) { thinned.add(out[idx]); idx += 2 }
            thinned.add(out.last())
            thinned
        } else out
        st.copy(points = finalPts)
    }

    fun straightenStrokes(strokes: List<InkStroke>): List<InkStroke> {
        val all = strokes.flatMap { it.points }
        if (all.size < 4) return strokes
        val meanX = all.map { it.x.toDouble() }.average()
        val meanY = all.map { it.y.toDouble() }.average()
        var num = 0.0; var den = 0.0
        for (p in all) {
            val dx = p.x - meanX; val dy = p.y - meanY
            num += dx * dy; den += dx * dx
        }
        if (den < 1e-3) return smoothStrokes(strokes)
        val maxRad = 28.0 * PI / 180.0
        val angle = max(-maxRad, min(maxRad, atan2(num, den)))
        val cosA = cos(-angle); val sinA = sin(-angle)
        val rotated = strokes.map { st ->
            st.copy(points = st.points.map { p ->
                val dx = p.x - meanX; val dy = p.y - meanY
                InkPoint((meanX + dx * cosA - dy * sinA).toFloat(), (meanY + dx * sinA + dy * cosA).toFloat(), p.pressure)
            }.toMutableList())
        }
        return smoothStrokes(rotated)
    }

    fun contextSearch(query: String, notebooks: List<Notebook>): List<SearchHit> {
        val q = query.trim().lowercase(Locale.US)
        if (q.isEmpty()) return emptyList()
        val hits = mutableListOf<SearchHit>()
        for (nb in notebooks) {
            if (nb.title.lowercase(Locale.US).contains(q)) {
                hits.add(SearchHit(nb, 0, "Title: ${nb.title}"))
            }
            nb.pages.forEachIndexed { idx, pg ->
                val parts = mutableListOf<String>()
                pg.textBoxes.forEach { parts.add(it.text) }
                pg.stickies.forEach { parts.add(it.text) }
                pg.tables.forEach { tb -> tb.cells.forEach { row -> parts.add(row.joinToString(" ")) } }
                pg.audioClips.forEach { c ->
                    c.transcript?.let { parts.add(it) }
                    c.summary?.let { parts.add(it) }
                }
                val joined = parts.joinToString(" ")
                val pos = joined.lowercase(Locale.US).indexOf(q)
                if (pos >= 0) {
                    val start = max(0, pos - 20)
                    val end = min(joined.length, pos + q.length + 36)
                    val snip = joined.substring(start, end).replace("\n", " ")
                    hits.add(SearchHit(nb, idx, "p.${idx + 1}: …$snip…"))
                    if (hits.size >= 40) return hits
                }
            }
        }
        return hits
    }

    fun extractiveSummary(raw: String): String {
        val cleaned = raw.trim()
        if (cleaned.isEmpty()) return "No transcript text provided."
        val sentences = cleaned
            .replace("! ", "!\n").replace("? ", "?\n").replace(". ", ".\n")
            .split("\n").map { it.trim() }.filter { it.length >= 8 }
        val kw = listOf("need to", "will ", "should ", "action", "todo", "follow up", "deadline", "tomorrow", "send", "review", "fix", "finish")
        val actions = sentences.filter { s -> kw.any { s.lowercase(Locale.US).contains(it) } }
        val out = mutableListOf("MEETING SUMMARY", "Key Points:")
        sentences.take(4).forEach { out.add("• $it") }
        if (actions.isNotEmpty()) {
            out.add("Action Items:")
            actions.take(4).forEach { out.add("☐ $it") }
        }
        return out.joinToString("\n")
    }

    fun fetchTodayCalendar(context: Context): List<String> {
        val cal = Calendar.getInstance().apply {
            set(Calendar.HOUR_OF_DAY, 0); set(Calendar.MINUTE, 0); set(Calendar.SECOND, 0)
        }
        val start = cal.timeInMillis
        val end = start + 86_400_000L
        val fmt = SimpleDateFormat("HH:mm", Locale.getDefault())
        val out = mutableListOf<String>()
        return try {
            val uri = CalendarContract.Events.CONTENT_URI
            val proj = arrayOf(CalendarContract.Events.TITLE, CalendarContract.Events.DTSTART, CalendarContract.Events.ALL_DAY)
            val sel = "${CalendarContract.Events.DTSTART} >= ? AND ${CalendarContract.Events.DTSTART} < ?"
            context.contentResolver.query(uri, proj, sel, arrayOf(start.toString(), end.toString()), "${CalendarContract.Events.DTSTART} ASC")?.use { cur ->
                while (cur.moveToNext()) {
                    val title = cur.getString(0) ?: "Event"
                    val dt = cur.getLong(1)
                    val allDay = cur.getInt(2) == 1
                    out.add("• ${if (allDay) "All Day" else fmt.format(Date(dt))} — $title")
                }
            }
            out
        } catch (_: Throwable) {
            emptyList()
        }
    }

    fun exportPageAsMarkdown(page: NotePage, title: String): String {
        val lines = mutableListOf("# $title")
        if (page.textBoxes.isNotEmpty()) {
            lines.add("\n## Text Notes")
            page.textBoxes.forEach { lines.add(it.text) }
        }
        if (page.stickies.isNotEmpty()) {
            lines.add("\n## Sticky Notes")
            page.stickies.forEach { lines.add("- ${it.text}") }
        }
        page.tables.forEach { tb ->
            lines.add("\n## Table")
            tb.cells.forEach { row -> lines.add("| " + row.joinToString(" | ") + " |") }
        }
        page.audioClips.forEach { c ->
            c.summary?.takeIf { it.isNotEmpty() }?.let { lines.add("\n## Audio Summary\n$it") }
        }
        return lines.joinToString("\n")
    }

    fun importMarkdown(raw: String, page: NotePage, layerID: String?): String {
        val tableRows = mutableListOf<MutableList<String>>()
        var diagramChain = listOf<String>()
        val textLines = mutableListOf<String>()

        for (line in raw.lines()) {
            val t = line.trim()
            if (t.isEmpty()) continue
            if (t.startsWith("|") && t.endsWith("|")) {
                if (t.contains("---")) continue
                val cols = t.trim('|').split("|").map { it.trim() }.toMutableList()
                if (cols.isNotEmpty()) tableRows.add(cols)
            } else if (t.contains("->") && diagramChain.isEmpty()) {
                diagramChain = t.split("->").map { it.trim() }.filter { it.isNotEmpty() }
            } else {
                val clean = t.removePrefix("### ").removePrefix("## ").removePrefix("# ")
                    .let { if (it.startsWith("- ")) "• " + it.drop(2) else if (it.startsWith("* ")) "• " + it.drop(2) else it }
                textLines.add(clean)
            }
        }

        var y = 96f
        if (textLines.isNotEmpty()) {
            val h = min(400f, textLines.size * 26f + 36f)
            page.textBoxes.add(NoteTextBox(
                layerID = layerID, text = textLines.joinToString("\n"),
                colorInt = Color.rgb(24, 30, 44), fontSize = 15f,
                x = 84f, y = y, width = min(620f, page.width - 140f), height = h
            ))
            y += h + 24f
        }
        if (tableRows.isNotEmpty()) {
            val maxCols = tableRows.maxOf { it.size }.coerceAtLeast(2)
            tableRows.forEach { while (it.size < maxCols) it.add("") }
            val h = max(2, tableRows.size) * 40f
            page.tables.add(NoteTable(
                layerID = layerID, rows = tableRows.size, cols = maxCols, cells = tableRows,
                x = 84f, y = min(y, page.height - 200f), width = min(620f, page.width - 140f), height = h
            ))
            y += h + 28f
        }
        if (diagramChain.size >= 2) {
            val nw = 136f; val nh = 54f; val gap = 42f
            var x = 84f
            val dy = min(y, page.height - 120f)
            val capped = diagramChain.take(4)
            capped.forEachIndexed { idx, label ->
                page.shapes.add(NoteShape(
                    layerID = layerID, kind = ShapeKind.CARD, colorInt = Color.rgb(37, 99, 235),
                    width = 2.4f, x1 = x, y1 = dy, x2 = x + nw, y2 = dy + nh, label = label
                ))
                if (idx + 1 < capped.size) {
                    page.shapes.add(NoteShape(
                        layerID = layerID, kind = ShapeKind.ARROW, colorInt = Color.rgb(37, 99, 235),
                        width = 2.4f, x1 = x + nw + 4f, y1 = dy + nh * 0.5f, x2 = x + nw + gap - 4f, y2 = dy + nh * 0.5f
                    ))
                }
                x += nw + gap
            }
        }
        return "Imported AI content (${textLines.size} lines, ${tableRows.size} table rows, ${diagramChain.size} nodes)"
    }
}

class MeetingAudioController(private val store: NotesStore) {
    private var recorder: MediaRecorder? = null
    private var player: MediaPlayer? = null
    private var activeFilename: String? = null
    private var recordStartMs: Long = 0L
    private val handler = Handler(Looper.getMainLooper())
    private var tickRunnable: Runnable? = null

    var isRecording: Boolean = false; private set
    var isPlaying: Boolean = false; private set

    val currentRecordingOffsetSec: Double?
        get() = if (isRecording) (System.currentTimeMillis() - recordStartMs) / 1000.0 else null

    var onStatus: ((String) -> Unit)? = null

    @Suppress("DEPRECATION")
    fun startRecording(): Boolean {
        stopPlayback()
        val (name, file) = store.newAudioFile()
        return try {
            val rec = MediaRecorder().apply {
                setAudioSource(MediaRecorder.AudioSource.MIC)
                setOutputFormat(MediaRecorder.OutputFormat.MPEG_4)
                setAudioEncoder(MediaRecorder.AudioEncoder.AAC)
                setAudioSamplingRate(22050)
                setAudioEncodingBitRate(64000)
                setOutputFile(file.absolutePath)
                prepare()
                start()
            }
            recorder = rec
            activeFilename = name
            recordStartMs = System.currentTimeMillis()
            isRecording = true
            onStatus?.invoke("🎙️ Recording meeting audio — strokes are synced for replay")
            true
        } catch (t: Throwable) {
            onStatus?.invoke("Microphone error: ${t.message}")
            false
        }
    }

    fun stopRecording(): AudioClip? {
        if (!isRecording) return null
        val name = activeFilename ?: return null
        val dur = max(0.5, (System.currentTimeMillis() - recordStartMs) / 1000.0)
        try { recorder?.stop() } catch (_: Throwable) {}
        try { recorder?.release() } catch (_: Throwable) {}
        recorder = null; activeFilename = null; isRecording = false
        return AudioClip(filename = name, durationSec = dur)
    }

    fun play(clip: AudioClip, onTick: (Double?) -> Unit) {
        stopPlayback()
        val file: File = store.audioFile(clip.filename)
        if (!file.exists()) { onStatus?.invoke("Audio file not found"); return }
        try {
            val mp = MediaPlayer().apply {
                setDataSource(file.absolutePath)
                prepare()
                setOnCompletionListener {
                    stopPlayback()
                    onTick(null)
                    onStatus?.invoke("Audio playback finished")
                }
                start()
            }
            player = mp
            isPlaying = true
            onStatus?.invoke("▶️ Playing audio with synchronized stroke replay…")
            val r = object : Runnable {
                override fun run() {
                    val pl = player
                    if (isPlaying && pl != null && pl.isPlaying) {
                        onTick(pl.currentPosition / 1000.0)
                        handler.postDelayed(this, 80)
                    }
                }
            }
            tickRunnable = r
            handler.post(r)
        } catch (t: Throwable) {
            onStatus?.invoke("Playback error: ${t.message}")
        }
    }

    fun stopPlayback() {
        tickRunnable?.let { handler.removeCallbacks(it) }
        tickRunnable = null
        try { player?.stop() } catch (_: Throwable) {}
        try { player?.release() } catch (_: Throwable) {}
        player = null
        isPlaying = false
    }
}
