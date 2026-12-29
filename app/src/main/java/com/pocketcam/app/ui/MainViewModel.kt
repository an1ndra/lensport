package com.pocketcam.app.ui

import android.app.Application
import androidx.lifecycle.AndroidViewModel
import com.pocketcam.app.camera.Frame
import com.pocketcam.app.camera.RuntimeState
import com.pocketcam.app.service.CameraRuntime
import kotlinx.coroutines.flow.StateFlow

/** Thin bridge between the Compose UI and the process-wide [CameraRuntime]. */
class MainViewModel(application: Application) : AndroidViewModel(application) {
    val state: StateFlow<RuntimeState>
    val frames: StateFlow<Frame?>

    init {
        CameraRuntime.init(application)
        state = CameraRuntime.state
        frames = CameraRuntime.frames
    }

    fun refreshNetwork() = CameraRuntime.refreshNetwork()
}
