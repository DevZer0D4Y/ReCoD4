package com.devz.cod4android;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Process;

/**
 * Runs in its own process (":restart"). The singleplayer and multiplayer engines
 * cannot share a process, so after the player switches modes in the game menu the
 * game process is ended here and the game started again in a fresh one, loading
 * the newly selected engine.
 */
public final class RestartActivity extends Activity {
    static final String EXTRA_PID = "pid";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        int pid = getIntent().getIntExtra(EXTRA_PID, -1);
        if (pid > 0)
            Process.killProcess(pid);
        Intent intent = new Intent(this, EngineActivity.class);
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
        startActivity(intent);
        finish();
        Runtime.getRuntime().exit(0);
    }
}
