package com.palco.app;

import android.app.NativeActivity;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.view.KeyEvent;
import android.view.View;
import android.view.WindowManager;
import android.view.inputmethod.InputMethodManager;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.concurrent.LinkedBlockingQueue;

// Atividade do Palco: a tela inteira é desenhada pelo código nativo (main_android.cpp).
// Aqui ficam só o teclado da tela e o seletor de pasta/arquivo do Android.
public class PalcoActivity extends NativeActivity {
    static {
        System.loadLibrary("palco");
    }

    private static final int PICK_FOLDER = 41;
    private static final int PICK_FILE = 42;
    private final LinkedBlockingQueue<Integer> chars = new LinkedBlockingQueue<>();

    // O código nativo recebe o caminho da pasta copiada ("" se cancelar).
    private static native void nativePicked(String path);

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        // no palco a tela não apaga sozinha
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        hideSystemBars();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemBars();
    }

    private void hideSystemBars() {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
    }

    // ---------- teclado

    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        if (e.getAction() == KeyEvent.ACTION_DOWN) {
            int c = e.getUnicodeChar(e.getMetaState());
            if (c != 0) chars.offer(c);
        } else if (e.getAction() == KeyEvent.ACTION_MULTIPLE && e.getKeyCode() == KeyEvent.KEYCODE_UNKNOWN && e.getCharacters() != null) {
            String s = e.getCharacters();
            for (int i = 0; i < s.length(); ) {
                int cp = s.codePointAt(i);
                chars.offer(cp);
                i += Character.charCount(cp);
            }
        }
        return super.dispatchKeyEvent(e);
    }

    public int pollUnicodeChar() {
        Integer c = chars.poll();
        return c == null ? 0 : c;
    }

    public void showKeyboard(final boolean show) {
        runOnUiThread(() -> {
            InputMethodManager imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
            View v = getWindow().getDecorView();
            if (show) imm.showSoftInput(v, InputMethodManager.SHOW_FORCED);
            else imm.hideSoftInputFromWindow(v.getWindowToken(), 0);
        });
    }

    // ---------- seletor (chamado pela thread do Palco, que espera nativePicked)

    public void pickFolder() {
        runOnUiThread(() -> {
            try {
                startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK_FOLDER);
            } catch (Exception ex) {
                nativePicked("");
            }
        });
    }

    public void pickFile() {
        runOnUiThread(() -> {
            try {
                Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                i.addCategory(Intent.CATEGORY_OPENABLE);
                i.setType("*/*");
                startActivityForResult(i, PICK_FILE);
            } catch (Exception ex) {
                nativePicked("");
            }
        });
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK_FOLDER && request != PICK_FILE) return;
        final Uri uri = (result == RESULT_OK && data != null) ? data.getData() : null;
        if (uri == null) {
            nativePicked("");
            return;
        }
        // A pasta pode estar no Google Drive, num pen drive ou em outro app: o Palco lê os WAV do
        // disco do próprio app, então copia para Palco/VS/<nome> (se já existe, usa a cópia).
        new Thread(() -> {
            String out = "";
            try {
                File base = getExternalFilesDir(null);
                if (base == null) base = getFilesDir();
                if (request == PICK_FOLDER) {
                    String rootId = DocumentsContract.getTreeDocumentId(uri);
                    Uri rootDoc = DocumentsContract.buildDocumentUriUsingTree(uri, rootId);
                    String name = displayName(rootDoc, "VS");
                    File dest = new File(new File(new File(base, "Palco"), "VS"), name);
                    if (!dest.exists()) {
                        File tmp = new File(dest.getPath() + ".copiando");
                        deleteTree(tmp);
                        copyTree(uri, rootId, tmp);
                        if (!tmp.renameTo(dest)) throw new Exception("rename");
                    }
                    out = dest.getAbsolutePath();
                } else {
                    String name = displayName(uri, "arquivo");
                    File dest = new File(new File(base, "Importados"), name);
                    dest.getParentFile().mkdirs();
                    copyFile(uri, dest);
                    out = dest.getAbsolutePath();
                }
            } catch (Exception ex) {
                out = "";
            }
            nativePicked(out);
        }).start();
    }

    private String displayName(Uri doc, String fallback) {
        try (Cursor c = getContentResolver().query(doc, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                String n = c.getString(0);
                if (n != null && !n.isEmpty()) return n.replace('/', '_');
            }
        } catch (Exception ignored) {
        }
        return fallback;
    }

    private void copyTree(Uri tree, String docId, File dest) throws Exception {
        dest.mkdirs();
        ContentResolver cr = getContentResolver();
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, docId);
        String[] cols = {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                         DocumentsContract.Document.COLUMN_MIME_TYPE};
        try (Cursor c = cr.query(children, cols, null, null, null)) {
            while (c != null && c.moveToNext()) {
                String id = c.getString(0);
                String name = c.getString(1).replace('/', '_');
                String mime = c.getString(2);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)) {
                    copyTree(tree, id, new File(dest, name));
                } else {
                    copyFile(DocumentsContract.buildDocumentUriUsingTree(tree, id), new File(dest, name));
                }
            }
        }
    }

    private void copyFile(Uri src, File dest) throws Exception {
        try (InputStream in = getContentResolver().openInputStream(src); OutputStream o = new FileOutputStream(dest)) {
            byte[] buf = new byte[1 << 20];
            int n;
            while ((n = in.read(buf)) > 0) o.write(buf, 0, n);
        }
    }

    private static void deleteTree(File f) {
        if (!f.exists()) return;
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) deleteTree(k);
        f.delete();
    }
}
