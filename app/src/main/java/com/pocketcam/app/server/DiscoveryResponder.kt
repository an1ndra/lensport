package com.pocketcam.app.server

import org.json.JSONObject
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress
import java.net.SocketException
import java.net.SocketTimeoutException

/**
 * Answers the Linux client's LAN discovery probes while the streaming server is running.
 * The reply contains only the app name, port and device name; the pairing code is never
 * broadcast, so discovery finds the camera but still requires the code (or a locally cached one).
 */
class DiscoveryResponder(
    private val portProvider: () -> Int,
    private val nameProvider: () -> String,
    private val instanceId: String,
) {
    @Volatile
    private var running = false
    private var socket: DatagramSocket? = null
    private var thread: Thread? = null

    fun start() {
        if (running) return
        running = true
        thread = Thread({ loop() }, "PocketCam-Discovery").apply {
            isDaemon = true
            start()
        }
    }

    fun stop() {
        running = false
        runCatching { socket?.close() }
        socket = null
        runCatching { thread?.join(600) }
        thread = null
    }

    private fun loop() {
        try {
            val udp = DatagramSocket(null).apply {
                reuseAddress = true
                broadcast = true
                soTimeout = 1000
                bind(InetSocketAddress(DISCOVERY_PORT))
            }
            socket = udp
            val buffer = ByteArray(512)
            while (running) {
                val packet = DatagramPacket(buffer, buffer.size)
                try {
                    udp.receive(packet)
                } catch (_: SocketTimeoutException) {
                    continue
                } catch (_: SocketException) {
                    break
                }
                val request = String(packet.data, packet.offset, packet.length, Charsets.UTF_8)
                if (request != REQUEST) continue
                val reply = JSONObject()
                    .put("app", "Lensport")
                    .put("version", "1.0")
                    .put("port", portProvider())
                    .put("name", nameProvider())
                    .put("id", instanceId)
                    .toString()
                    .toByteArray(Charsets.UTF_8)
                runCatching {
                    udp.send(DatagramPacket(reply, reply.size, packet.address, packet.port))
                }
            }
        } catch (_: Exception) {
            // Port already in use or no network: discovery is optional; streaming still works.
        } finally {
            runCatching { socket?.close() }
            socket = null
        }
    }

    companion object {
        const val DISCOVERY_PORT = 47777
        const val REQUEST = "POCKETCAM_DISCOVER_V1"
    }
}
