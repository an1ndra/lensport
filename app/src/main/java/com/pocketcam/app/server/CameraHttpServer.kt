package com.pocketcam.app.server

import com.pocketcam.app.camera.ControlResult
import com.pocketcam.app.camera.Frame
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.net.BindException
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.URLDecoder
import java.nio.charset.StandardCharsets
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicInteger

/**
 * Tiny dependency-free HTTP server embedded in the phone app.
 *
 * Endpoints:
 *   GET  /                 landing text (no token needed, no private data)
 *   GET  /status           JSON snapshot, requires token
 *   GET  /view             HTML page with an <img> playing the stream (browsers, OBS Browser Source)
 *   GET  /video            multipart/x-mixed-replace MJPEG stream, requires token
 *   GET  /snapshot         one JPEG, requires token
 *   POST /control?action=  control command, requires token
 *
 * The token is read from the `X-PocketCam-Token` header or a `token=` query parameter.
 * Every response closes its connection; there is no keep-alive state to manage.
 */
class CameraHttpServer(
    private val preferredPort: Int,
    private val tokenProvider: () -> String,
    private val frameProvider: () -> Frame?,
    private val statusProvider: () -> String,
    private val controlHandler: (action: String, value: String?) -> ControlResult,
    private val clientListener: (Int) -> Unit,
) {
    @Volatile
    private var running = false
    private var serverSocket: ServerSocket? = null
    private val executor = Executors.newCachedThreadPool { runnable ->
        Thread(runnable, "PocketCam-HTTP").apply { isDaemon = true }
    }
    private val activeSockets: MutableSet<Socket> = ConcurrentHashMap.newKeySet()
    private val videoClients = AtomicInteger(0)

    @Volatile
    var port: Int = preferredPort
        private set

    /** Binds the first free port at or after [preferredPort] and starts accepting connections. */
    @Throws(IOException::class)
    fun start(): Int {
        var lastError: IOException? = null
        for (candidate in preferredPort..(preferredPort + MAX_PORT_PROBES)) {
            val socket = ServerSocket()
            try {
                socket.reuseAddress = true
                socket.bind(InetSocketAddress(candidate))
            } catch (e: BindException) {
                lastError = e
                runCatching { socket.close() }
                continue
            } catch (e: IOException) {
                lastError = e
                runCatching { socket.close() }
                break
            }
            serverSocket = socket
            port = candidate
            running = true
            Thread({ acceptLoop(socket) }, "PocketCam-Accept").apply {
                isDaemon = true
                start()
            }
            return candidate
        }
        throw lastError ?: IOException("No free port available")
    }

    fun stop() {
        running = false
        runCatching { serverSocket?.close() }
        serverSocket = null
        activeSockets.forEach { runCatching { it.close() } }
        activeSockets.clear()
        executor.shutdownNow()
        videoClients.set(0)
    }

    private fun acceptLoop(server: ServerSocket) {
        while (running) {
            val socket = try {
                server.accept()
            } catch (_: IOException) {
                if (!running) break
                continue
            }
            activeSockets.add(socket)
            try {
                executor.execute {
                    try {
                        handle(socket)
                    } catch (_: Exception) {
                        // A client that disconnects mid-response is normal; just clean up.
                    } finally {
                        activeSockets.remove(socket)
                        runCatching { socket.close() }
                    }
                }
            } catch (_: RejectedExecutionException) {
                activeSockets.remove(socket)
                runCatching { socket.close() }
            }
        }
    }

    private fun handle(socket: Socket) {
        socket.soTimeout = REQUEST_TIMEOUT_MS
        socket.tcpNoDelay = true
        val input = BufferedInputStream(socket.getInputStream())
        val output = BufferedOutputStream(socket.getOutputStream())
        val request = readRequest(input) ?: return

        val target = request.target
        val path = target.substringBefore('?').let { if (it.length > 1) it.trimEnd('/') else it }
        val query = parseQuery(target.substringAfter('?', ""))

        if (request.method == "OPTIONS") {
            respond(output, 204, "text/plain", ByteArray(0))
            return
        }

        when (path) {
            "/" -> {
                respond(
                    output,
                    200,
                    "text/plain; charset=utf-8",
                    "Lensport is running. Pair with the phone's address and pairing code.\n"
                        .toByteArray(StandardCharsets.UTF_8),
                )
                return
            }
            "/status", "/snapshot", "/view", "/video", "/control" -> Unit
            else -> {
                respondJson(output, 404, errorJson("not_found", "Unknown endpoint."))
                return
            }
        }

        if (!isAuthorized(request, query)) {
            respondJson(output, 401, errorJson("unauthorized", "Pairing code is missing or incorrect."))
            return
        }

        when (path) {
            "/status" -> {
                respond(
                    output,
                    200,
                    "application/json; charset=utf-8",
                    statusProvider().toByteArray(StandardCharsets.UTF_8),
                )
            }
            "/snapshot" -> {
                val frame = frameProvider()
                if (frame == null) {
                    respondJson(
                        output,
                        503,
                        errorJson("no_frame", "No camera frames yet. Wait a moment and try again."),
                    )
                } else {
                    respond(
                        output,
                        200,
                        "image/jpeg",
                        frame.data,
                        extraHeaders = mapOf("X-Frame-Seq" to frame.seq.toString()),
                    )
                }
            }
            "/view" -> {
                // Minimal HTML wrapper so a browser or OBS Browser Source can play the MJPEG stream
                // in an <img> tag. The token is alphanumeric, so it is safe inside the query string.
                val html = """
                    <!doctype html>
                    <html lang="en">
                    <head>
                    <meta charset="utf-8">
                    <meta name="viewport" content="width=device-width, initial-scale=1">
                    <title>Lensport</title>
                    <style>
                    html,body{margin:0;height:100%;background:#000;overflow:hidden}
                    img{display:block;width:100vw;height:100vh;object-fit:contain}
                    </style>
                    </head>
                    <body><img src="/video?token=${tokenProvider()}" alt="Lensport live stream"></body>
                    </html>
                """.trimIndent()
                respond(output, 200, "text/html; charset=utf-8", html.toByteArray(StandardCharsets.UTF_8))
            }
            "/control" -> {
                val action = query["action"] ?: request.headers["x-pocketcam-action"]
                if (action.isNullOrBlank()) {
                    respondJson(output, 400, errorJson("missing_action", "Add an action, for example action=torch&value=on."))
                    return
                }
                val result = controlHandler(action, query["value"])
                val json = JSONObject()
                    .put("ok", result.ok)
                    .put("message", result.message)
                    .toString()
                respondJson(output, if (result.ok) 200 else 409, json)
            }
            "/video" -> streamVideo(socket, output)
        }
    }

    private fun streamVideo(socket: Socket, output: BufferedOutputStream) {
        try {
            // Low latency: keep the kernel send queue small and disable Nagle so a slow client
            // cannot build a multi-second backlog of stale frames. The loop always sends the
            // latest frame once the previous write returns.
            runCatching { socket.tcpNoDelay = true }
            runCatching { socket.sendBufferSize = STREAM_SEND_BUFFER_BYTES }
            val headers = buildString {
                append("HTTP/1.1 200 OK\r\n")
                append("Content-Type: multipart/x-mixed-replace; boundary=$BOUNDARY\r\n")
                append("Cache-Control: no-store, no-cache, must-revalidate\r\n")
                append("Pragma: no-cache\r\n")
                append("Connection: close\r\n")
                append("Access-Control-Allow-Origin: *\r\n")
                append("\r\n")
            }
            output.write(headers.toByteArray(StandardCharsets.ISO_8859_1))
            output.flush()

            val count = videoClients.incrementAndGet()
            clientListener(count)

            var lastSeq = -1L
            while (running && !socket.isClosed) {
                val frame = frameProvider()
                if (frame != null && frame.seq != lastSeq) {
                    lastSeq = frame.seq
                    val partHeader = buildString {
                        append("--$BOUNDARY\r\n")
                        append("Content-Type: image/jpeg\r\n")
                        append("Content-Length: ${frame.data.size}\r\n")
                        append("X-Frame-Seq: ${frame.seq}\r\n")
                        append("X-Frame-Width: ${frame.width}\r\n")
                        append("X-Frame-Height: ${frame.height}\r\n")
                        append("\r\n")
                    }
                    output.write(partHeader.toByteArray(StandardCharsets.ISO_8859_1))
                    output.write(frame.data)
                    output.write(CRLF)
                    output.flush()
                } else {
                    try {
                        Thread.sleep(FRAME_POLL_MS)
                    } catch (_: InterruptedException) {
                        Thread.currentThread().interrupt()
                        break
                    }
                }
            }
        } catch (_: IOException) {
            // Client went away or the server is shutting down.
        } finally {
            val count = videoClients.updateAndGet { current -> (current - 1).coerceAtLeast(0) }
            clientListener(count)
            runCatching { socket.close() }
        }
    }

    private fun isAuthorized(request: Request, query: Map<String, String>): Boolean {
        val supplied = request.headers["x-pocketcam-token"] ?: query["token"] ?: return false
        val expected = tokenProvider()
        return expected.isNotBlank() && supplied.trim().equals(expected, ignoreCase = true)
    }

    private fun respondJson(output: BufferedOutputStream, status: Int, json: String) {
        respond(output, status, "application/json; charset=utf-8", json.toByteArray(StandardCharsets.UTF_8))
    }

    private fun errorJson(code: String, message: String): String =
        JSONObject().put("ok", false).put("error", code).put("message", message).toString()

    private fun respond(
        output: BufferedOutputStream,
        status: Int,
        contentType: String,
        body: ByteArray,
        extraHeaders: Map<String, String> = emptyMap(),
    ) {
        val head = buildString {
            append("HTTP/1.1 $status ${reasonPhrase(status)}\r\n")
            append("Content-Type: $contentType\r\n")
            append("Content-Length: ${body.size}\r\n")
            append("Cache-Control: no-store\r\n")
            append("Connection: close\r\n")
            append("Access-Control-Allow-Origin: *\r\n")
            for ((name, value) in extraHeaders) append("$name: $value\r\n")
            append("\r\n")
        }
        output.write(head.toByteArray(StandardCharsets.ISO_8859_1))
        if (body.isNotEmpty()) output.write(body)
        output.flush()
    }

    private fun readRequest(input: BufferedInputStream): Request? {
        val requestLine = readLine(input) ?: return null
        val parts = requestLine.split(' ')
        if (parts.size < 2) return null
        val headers = HashMap<String, String>()
        while (true) {
            val line = readLine(input) ?: break
            if (line.isEmpty()) break
            val colon = line.indexOf(':')
            if (colon > 0) {
                headers[line.substring(0, colon).trim().lowercase()] =
                    line.substring(colon + 1).trim()
            }
            if (headers.size > 100) return null
        }
        // We do not use request bodies. Drain small ones so closing the socket does not reset the response.
        val bodyLength = headers["content-length"]?.toIntOrNull()?.coerceAtLeast(0) ?: 0
        if (bodyLength in 1..65536) {
            var remaining = bodyLength
            val scratch = ByteArray(4096)
            while (remaining > 0) {
                val read = input.read(scratch, 0, minOf(scratch.size, remaining))
                if (read < 0) break
                remaining -= read
            }
        }
        return Request(parts[0].uppercase(), parts[1], headers)
    }

    private fun readLine(input: BufferedInputStream): String? {
        val out = ByteArrayOutputStream()
        while (true) {
            val b = input.read()
            if (b == -1) return if (out.size() == 0) null else out.toString(StandardCharsets.ISO_8859_1.name())
            if (b == '\n'.code) return out.toString(StandardCharsets.ISO_8859_1.name())
            if (b != '\r'.code) out.write(b)
            if (out.size() > MAX_LINE_BYTES) return null
        }
    }

    private fun parseQuery(raw: String): Map<String, String> {
        if (raw.isEmpty()) return emptyMap()
        val result = HashMap<String, String>()
        for (pair in raw.split('&')) {
            if (pair.isEmpty()) continue
            val key = pair.substringBefore('=')
            val value = if ('=' in pair) pair.substringAfter('=') else ""
            try {
                result[URLDecoder.decode(key, "UTF-8")] = URLDecoder.decode(value, "UTF-8")
            } catch (_: IllegalArgumentException) {
                // Ignore malformed percent escapes instead of failing the whole request.
            }
        }
        return result
    }

    private fun reasonPhrase(status: Int): String = when (status) {
        200 -> "OK"
        204 -> "No Content"
        400 -> "Bad Request"
        401 -> "Unauthorized"
        404 -> "Not Found"
        409 -> "Conflict"
        503 -> "Service Unavailable"
        else -> "OK"
    }

    private data class Request(
        val method: String,
        val target: String,
        val headers: Map<String, String>,
    )

    private companion object {
        const val BOUNDARY = "frame"
        const val REQUEST_TIMEOUT_MS = 5000
        const val FRAME_POLL_MS = 10L
        const val MAX_LINE_BYTES = 8192
        const val MAX_PORT_PROBES = 20
        const val STREAM_SEND_BUFFER_BYTES = 128 * 1024
        val CRLF = "\r\n".toByteArray(StandardCharsets.ISO_8859_1)
    }
}
