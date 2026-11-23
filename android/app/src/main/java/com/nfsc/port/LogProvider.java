// nfsc-android: SpeedBreaker: Carbon on Android. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

/**
 * Hands the copy of the log NfscActivity.shareFile made (cache/nfsc-log.txt) to the app the player picked, and nothing
 * else: one read-only file, only with the permission the share grants.
 */
public class LogProvider extends ContentProvider {
    static final String NAME = "nfsc-log.txt";

    static File report(Context c) { return new File(c.getCacheDir(), NAME); }
    static Uri uri(Context c) { return Uri.parse("content://" + c.getPackageName() + ".logs/" + NAME); }

    @Override
    public boolean onCreate() { return true; }

    @Override
    public String getType(Uri uri) { return "text/plain"; }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        return ParcelFileDescriptor.open(report(getContext()), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] args, String order) {
        String[] columns = projection != null ? projection : new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        Object[] row = new Object[columns.length];
        for (int i = 0; i < columns.length; i++)
            row[i] = OpenableColumns.DISPLAY_NAME.equals(columns[i]) ? NAME
                   : OpenableColumns.SIZE.equals(columns[i]) ? (Object) report(getContext()).length() : null;
        MatrixCursor c = new MatrixCursor(columns, 1);
        c.addRow(row);
        return c;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) { return null; }

    @Override
    public int delete(Uri uri, String selection, String[] args) { return 0; }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] args) { return 0; }
}
