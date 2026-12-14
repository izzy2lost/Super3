package com.izzy2lost.super3

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.view.LayoutInflater
import android.view.View
import android.widget.LinearLayout
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import com.google.android.material.button.MaterialButton

/**
 * First run: the game folders of each system (Model 3, Model 2, Model 1,
 * System 32). Any number of folders per system; at least one folder in all.
 * The data folder is optional and set from the menu.
 */
class SetupWizardActivity : AppCompatActivity() {
    private val prefs by lazy { getSharedPreferences("super3_prefs", MODE_PRIVATE) }

    private lateinit var btnFinish: MaterialButton
    private val folderTexts = HashMap<GameSystem, TextView>()
    private var pendingSystem: GameSystem? = null

    private val pickFolder =
        registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
            val system = pendingSystem
            pendingSystem = null
            if (uri != null && system != null) {
                persistTreePermission(uri)
                GameFolders.add(this, system, uri)
                updateFolders()
            }
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        applyImmersiveMode()

        if (prefs.getBoolean("setup_complete", false) || GameFolders.hasAny(this)) {
            prefs.edit().putBoolean("setup_complete", true).apply()
            goToMain()
            return
        }

        setContentView(R.layout.activity_setup_wizard)

        val setupRoot: View = findViewById(R.id.setup_root)
        val setupCard: View = findViewById(R.id.setup_card)
        setupRoot.post {
            val target = (setupRoot.height * 0.92f).toInt()
            if (target > 0) {
                setupCard.minimumHeight = target
            }
        }

        val container: LinearLayout = findViewById(R.id.system_folders)
        val inflater = LayoutInflater.from(this)
        for (system in GameSystem.entries) {
            val row = inflater.inflate(R.layout.item_setup_system, container, false)
            row.findViewById<TextView>(R.id.system_name).text = system.label
            folderTexts[system] = row.findViewById(R.id.system_folders_text)
            row.findViewById<MaterialButton>(R.id.btn_add_folder).setOnClickListener {
                pendingSystem = system
                pickFolder.launch(null)
            }
            container.addView(row)
        }

        btnFinish = findViewById(R.id.btn_wizard_next)
        btnFinish.setOnClickListener { finishSetup() }

        updateFolders()
    }

    private fun updateFolders() {
        for ((system, text) in folderTexts) {
            val folders = GameFolders.get(this, system)
            text.text =
                if (folders.isEmpty()) getString(R.string.folders_none)
                else folders.joinToString("\n") { GameFolders.displayName(this, it) }
        }
        btnFinish.isEnabled = GameFolders.hasAny(this)
    }

    private fun finishSetup() {
        prefs.edit().putBoolean("setup_complete", true).apply()
        goToMain()
    }

    private fun goToMain() {
        startActivity(Intent(this, MainActivity::class.java))
        finish()
    }

    private fun persistTreePermission(uri: Uri) {
        val flags = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
        try {
            contentResolver.takePersistableUriPermission(uri, flags)
        } catch (_: SecurityException) {
        }
    }
}
