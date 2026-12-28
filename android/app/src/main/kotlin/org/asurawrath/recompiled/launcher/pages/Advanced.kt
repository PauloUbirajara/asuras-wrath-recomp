package org.asurawrath.recompiled.launcher.pages

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import com.google.android.material.textfield.TextInputEditText
import com.google.android.material.textfield.TextInputLayout
import androidx.core.widget.doAfterTextChanged
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.ENV_PREFIX

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Advanced: environment variables ---------------------------------------

internal fun LauncherActivity.setupEnv() {
    val rows = findViewById<LinearLayout>(R.id.env_rows)
    val text = findViewById<TextView>(R.id.env_text)
    val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
    findViewById<Button>(R.id.env_add).setOnClickListener {
        val row = envRow(rows, "", "")
        rows.addView(row)
        row.findViewById<View>(R.id.env_name).requestFocus()
    }
    findViewById<Button>(R.id.env_paste).setOnClickListener {
        clipboard.primaryClip?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.coerceToText(this)?.let {
            text.text = it.toString()
        }
    }
    findViewById<Button>(R.id.env_apply_text).setOnClickListener {
        val read = parseEnv(text.text.toString())
        if (read.isEmpty()) {
            toast(getString(R.string.env_none_found))
            return@setOnClickListener
        }
        writeEnv(config.withPrefix(ENV_PREFIX).toMap() + read)
        text.text = ""
        refreshEnv()
        toast(resources.getQuantityString(R.plurals.env_added, read.size, read.size))
    }
    findViewById<Button>(R.id.env_copy).setOnClickListener {
        val lines = config.withPrefix(ENV_PREFIX).joinToString("") { (n, v) -> "$n=$v\n" }
        clipboard.setPrimaryClip(ClipData.newPlainText(getString(R.string.env_title), lines))
        toast(getString(R.string.env_copied))
    }
    findViewById<Button>(R.id.env_clear).setOnClickListener {
        writeEnv(emptyMap())
        refreshEnv()
    }
}

/** The rows: launcher.cfg's variables (rows being typed are dropped). */
internal fun LauncherActivity.refreshEnv() {
    val rows = findViewById<LinearLayout>(R.id.env_rows)
    rows.removeAllViews()
    for ((name, value) in config.withPrefix(ENV_PREFIX)) rows.addView(envRow(rows, name, value))
}

internal fun LauncherActivity.envRow(parent: ViewGroup, name: String, value: String): View {
    val row = LayoutInflater.from(this).inflate(R.layout.env_row, parent, false)
    val box = row.findViewById<TextInputLayout>(R.id.env_name_box)
    val nameField = row.findViewById<TextInputEditText>(R.id.env_name)
    val valueField = row.findViewById<TextInputEditText>(R.id.env_value)
    nameField.setText(name)
    valueField.setText(value)
    val changed = { _: android.text.Editable? ->
        val n = nameField.text.toString().trim()
        box.error = if (n.isNotEmpty() && !envName.matches(n)) getString(R.string.env_invalid) else null
        storeEnv()
    }
    nameField.doAfterTextChanged(changed)
    valueField.doAfterTextChanged(changed)
    row.findViewById<Button>(R.id.env_remove).setOnClickListener {
        parent.removeView(row)
        storeEnv()
    }
    return row
}

/** The rows into launcher.cfg: valid names only, the first of a name wins. */
internal fun LauncherActivity.storeEnv() {
    val rows = findViewById<LinearLayout>(R.id.env_rows)
    val env = LinkedHashMap<String, String>()
    for (i in 0 until rows.childCount) {
        val row = rows.getChildAt(i)
        val n = row.findViewById<TextView>(R.id.env_name).text.toString().trim()
        if (envName.matches(n) && n !in env) env[n] = row.findViewById<TextView>(R.id.env_value).text.toString()
    }
    writeEnv(env)
}

internal fun LauncherActivity.writeEnv(env: Map<String, String>) {
    if (env == config.withPrefix(ENV_PREFIX).toMap()) return
    config.removePrefix(ENV_PREFIX)
    for ((n, v) in env) config[ENV_PREFIX + n] = v
    config.save()
}

/** NAME=value lines: an env.txt, shell export lines, launcher.cfg env. lines; # comments. */
internal fun LauncherActivity.parseEnv(text: String): Map<String, String> {
    val env = LinkedHashMap<String, String>()
    for (raw in text.lines()) {
        var line = raw.trim()
        if (line.isEmpty() || line.startsWith("#")) continue
        line = line.removePrefix("export ").removePrefix(ENV_PREFIX)
        val eq = line.indexOf('=')
        if (eq <= 0) continue
        val n = line.substring(0, eq).trim()
        var v = line.substring(eq + 1).trim()
        if (v.length >= 2 && (v[0] == '"' || v[0] == '\'') && v.last() == v[0]) v = v.substring(1, v.length - 1)
        if (envName.matches(n)) env[n] = v
    }
    return env
}
