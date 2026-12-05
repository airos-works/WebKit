/* Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause */
// Installed in the viewer's head, before viewer.mjs starts the application.
// PDF.js replaces window.print with a service that assumes a synchronous
// native dialog. Keep the browser entry point for Haiku's asynchronous host.
Object.defineProperty(window, 'summitNativePDFPrint', {value: window.print.bind(window)});
document.addEventListener('webviewerloaded', () => {
    PDFViewerApplicationOptions.setAll({
        disablePreferences: true,
        disableHistory: true,
        defaultUrl: '',
        enableScripting: false,
        annotationEditorMode: -1,
        annotationMode: 1,
        enableAltTextModelDownload: false,
        enableGuessAltText: false,
        enableSignatureEditor: false,
        enableSplitMerge: false,
        supportsIntegratedFind: false,
        supportsPrinting: true,
        externalLinkTarget: 4,
        sidebarViewOnLoad: 0
    });
}, { once: true });
