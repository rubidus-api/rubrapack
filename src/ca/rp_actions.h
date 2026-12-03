// rp_actions.h - Windows Installer's actions and what each is doing, in English: the status line's
// texts (ui.c; a pack translates them, "Action.<name>") and the headings of the details box and of the
// finished pages' box (rubrapack_ca.c), which are in English in every language (owner 2026-12-01).
// X(name, text, the template of the line the log gets for each item, or NULL)
#ifndef RP_ACTIONS_H
#define RP_ACTIONS_H

#define RP_ACTIONS(X) \
    X(AppSearch, "Searching for installed applications", "Property: [1], Signature: [2]") \
    X(CostFinalize, "Computing space requirements", NULL) \
    X(CostInitialize, "Computing space requirements", NULL) \
    X(CreateFolders, "Creating folders", "Folder: [1]") \
    X(CreateShortcuts, "Creating shortcuts", "Shortcut: [1]") \
    X(DeleteServices, "Deleting services", "Service: [1]") \
    X(DuplicateFiles, "Creating duplicate files", "File: [1], Directory: [9], Size: [6]") \
    X(FileCost, "Computing space requirements", NULL) \
    X(FindRelatedProducts, "Searching for related applications", "Found application: [1]") \
    X(GenerateScript, "Generating script operations for action:", "[1]") \
    X(InstallFiles, "Copying new files", "File: [1], Directory: [9], Size: [6]") \
    X(InstallServices, "Installing new services", "Service: [2]") \
    X(InstallValidate, "Validating install", NULL) \
    X(LaunchConditions, "Evaluating launch conditions", NULL) \
    X(MigrateFeatureStates, "Migrating feature states from related applications", "Application: [1]") \
    X(MoveFiles, "Moving files", "File: [1], Directory: [9], Size: [6]") \
    X(PatchFiles, "Patching files", "File: [1], Directory: [2], Size: [3]") \
    X(ProcessComponents, "Updating component registration", NULL) \
    X(PublishFeatures, "Publishing product features", "Feature: [1]") \
    X(PublishProduct, "Publishing product information", NULL) \
    X(RegisterClassInfo, "Registering class servers", "Class ID: [1]") \
    X(RegisterExtensionInfo, "Registering extension servers", "Extension: [1]") \
    X(RegisterFonts, "Registering fonts", "Font: [1]") \
    X(RegisterMIMEInfo, "Registering MIME info", "MIME Content Type: [1], Extension: [2]") \
    X(RegisterProduct, "Registering product", "[1]") \
    X(RegisterProgIdInfo, "Registering program identifiers", "ProgID: [1]") \
    X(RegisterUser, "Registering user", "[1]") \
    X(RemoveEnvironmentStrings, "Updating environment strings", "Name: [1], Value: [2], Action [3]") \
    X(RemoveExistingProducts, "Removing the older version", "Application: [1], Command line: [2]") \
    X(RemoveFiles, "Removing files", "File: [1], Directory: [9]") \
    X(RemoveFolders, "Removing folders", "Folder: [1]") \
    X(RemoveIniValues, "Removing INI file entries", "File: [1], Section: [2], Key: [3], Value: [4]") \
    X(RemoveRegistryValues, "Removing system registry values", "Key: [1], Name: [2]") \
    X(RemoveShortcuts, "Removing shortcuts", "Shortcut: [1]") \
    X(Rollback, "Rolling back action:", "[1]") \
    X(RollbackCleanup, "Removing backup files", "File: [1]") \
    X(StartServices, "Starting services", "Service: [1]") \
    X(StopServices, "Stopping services", "Service: [1]") \
    X(UnpublishFeatures, "Unpublishing product features", "Feature: [1]") \
    X(UnregisterClassInfo, "Unregistering class servers", "Class ID: [1]") \
    X(UnregisterExtensionInfo, "Unregistering extension servers", "Extension: [1]") \
    X(UnregisterFonts, "Unregistering fonts", "Font: [1]") \
    X(UnregisterMIMEInfo, "Unregistering MIME info", "MIME Content Type: [1], Extension: [2]") \
    X(UnregisterProgIdInfo, "Unregistering program identifiers", "ProgID: [1]") \
    X(WriteEnvironmentStrings, "Updating environment strings", "Name: [1], Value: [2], Action [3]") \
    X(WriteIniValues, "Writing INI file values", "File: [1], Section: [2], Key: [3], Value: [4]") \
    X(WriteRegistryValues, "Writing system registry values", "Key: [1], Name: [2], Value: [3]")

#endif
