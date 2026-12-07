package com.android.updater;

import android.app.Activity;
import android.os.Bundle;
import android.widget.Toast;

/** Says that there are no online updates and closes. */
public class NoUpdates extends Activity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Toast.makeText(this, R.string.no_updates, Toast.LENGTH_LONG).show();
        finish();
    }
}
