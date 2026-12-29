// SPDX-License-Identifier: GPL-3.0-or-later

// Loaded into iDroid's installer (idroid-installd) in iOS. Having put an app into its container, the
// installer asks LaunchServices to rebuild its whole database: more than a thousand of the system's
// apps and extensions, over a minute of work. Here only the app being installed is registered, the
// way installd does it: ask installd for the app's record, hand that to LaunchServices. If this does
// not work, the rebuild follows. Declares what it needs of iOS itself, so that no SDK is needed.
typedef signed char BOOL;
typedef struct objc_method* Method;
typedef struct { unsigned long at, count; } NSRange;
typedef BOOL (*Rebuild)(id, SEL, BOOL, BOOL, BOOL);

__attribute__((objc_root_class)) @interface NSObject
+ (instancetype)new;
@end
@interface NSString : NSObject
- (NSString*)stringByAppendingPathComponent:(NSString*)name;
- (BOOL)isEqual:(id)other;
@end
@interface NSConstantString : NSString
@end
@interface NSError : NSObject
@end
@interface NSArray<T> : NSObject
@property(readonly) unsigned long count;
- (T)objectAtIndex:(unsigned long)index;
- (NSArray*)subarrayWithRange:(NSRange)range;
@end
@interface NSSet : NSObject
- (NSArray*)allObjects;
@end
@interface NSDictionary : NSObject
- (id)objectForKey:(id)key;
@end
@interface NSData : NSObject
+ (NSData*)dataWithContentsOfFile:(NSString*)file;
@end
@interface NSPropertyListSerialization : NSObject
+ (id)propertyListWithData:(NSData*)data options:(unsigned long)options format:(void*)format error:(NSError**)error;
@end
@interface NSFileManager : NSObject
+ (NSFileManager*)defaultManager;
- (NSArray<NSString*>*)contentsOfDirectoryAtPath:(NSString*)path error:(NSError**)error;
- (BOOL)fileExistsAtPath:(NSString*)path;
@end
@interface NSUUID : NSObject
+ (NSUUID*)UUID;
@end
@interface NSNumber : NSObject
+ (NSNumber*)numberWithUnsignedInt:(unsigned)value;
@end
@interface LSOperationRequestContext : NSObject
- (void)setTargetUserID:(NSNumber*)user;
@end
@interface LSApplicationRecord : NSObject  // what installd knows of an app
- (NSSet*)associatedPersonas;
@end
@interface LSApplicationWorkspace : NSObject
- (id)registerContainerizedApplicationWithInstallationRecord:(LSApplicationRecord*)app
                                extensionInstallationRecords:(NSArray*)extensions
                                        personaUniqueStrings:(NSArray*)personas
                                               operationUUID:(NSUUID*)operation
                                              requestContext:(LSOperationRequestContext*)context
                                                saveObserver:(id)observer
                                           registrationError:(NSError**)error;
@end

extern void NSLog(NSString* format, ...);
extern Class objc_getClass(const char* name);
extern Method class_getInstanceMethod(Class class, SEL name);
extern void* method_setImplementation(Method method, void* implementation);
extern NSArray* MobileInstallationGetContainerizedAppBundleRecordsForLaunchServices(NSString* app, NSDictionary* options,
                                                                                    NSError** error);

static const unsigned kMobile = 501;  // the user whose apps these are; the installer runs as root
static Rebuild g_rebuild;

static NSDictionary* read_list(NSString* file) {
  NSData* data = [NSData dataWithContentsOfFile:file];
  return data ? [NSPropertyListSerialization propertyListWithData:data options:0 format:0 error:0] : 0;
}

static BOOL register_app(LSApplicationWorkspace* workspace, NSString* app) {
  NSError* error = 0;
  NSArray* records = MobileInstallationGetContainerizedAppBundleRecordsForLaunchServices(app, 0, &error);
  if (!records.count) {
    NSLog(@"installd does not report %@: %@", app, error);
    return 0;
  }
  LSApplicationRecord* record = [records objectAtIndex:0];
  NSRange rest = {1, records.count - 1};
  LSOperationRequestContext* context = [(id)objc_getClass("LSOperationRequestContext") new];
  [context setTargetUserID:[NSNumber numberWithUnsignedInt:kMobile]];
  id done = [workspace registerContainerizedApplicationWithInstallationRecord:record
                                                 extensionInstallationRecords:[records subarrayWithRange:rest]
                                                         personaUniqueStrings:[[record associatedPersonas] allObjects]
                                                                operationUUID:[NSUUID UUID]
                                                               requestContext:context
                                                                 saveObserver:0
                                                            registrationError:&error];
  NSLog(@"%@ registered alone: %d %@", app, done != 0, error);
  return done != 0;
}

// The installer's journals tell which app it is at: one without a mark for its end. An app that is
// not in its place was taken back, which only a rebuild tells LaunchServices.
static BOOL register_pending(LSApplicationWorkspace* workspace) {
  NSString* journals = @"/private/var/mobile/Library/iDroidInstallTransactions";
  NSString* containers = @"/private/var/containers/Bundle/Application";
  NSFileManager* files = [NSFileManager defaultManager];
  BOOL any = 0;
  NSArray<NSString*>* names = [files contentsOfDirectoryAtPath:journals error:0];
  for (unsigned long i = 0; i < names.count; ++i) {
    NSString* entry = [journals stringByAppendingPathComponent:[names objectAtIndex:i]];
    NSDictionary* journal = read_list([entry stringByAppendingPathComponent:@".install.plist"]);
    if (!journal || [files fileExistsAtPath:[entry stringByAppendingPathComponent:@".committed"]] ||
        [files fileExistsAtPath:[entry stringByAppendingPathComponent:@".rolled-back"]])
      continue;
    NSString* app = [journal objectForKey:@"id"];
    NSString* bundle = [[containers stringByAppendingPathComponent:[journal objectForKey:@"container"]]
        stringByAppendingPathComponent:[journal objectForKey:@"next"]];
    NSDictionary* info = read_list([bundle stringByAppendingPathComponent:@"Info.plist"]);
    if (![app isEqual:[info objectForKey:@"CFBundleIdentifier"]] || !register_app(workspace, app)) return 0;
    any = 1;
  }
  return any;
}

static BOOL rebuild(id self, SEL name, BOOL system, BOOL internal, BOOL user) {
  @autoreleasepool {
    return register_pending(self) || g_rebuild(self, name, system, internal, user);
  }
}

__attribute__((constructor)) static void start(void) {
  Method method = class_getInstanceMethod(objc_getClass("LSApplicationWorkspace"),
                                          @selector(_LSPrivateRebuildApplicationDatabasesForSystemApps:internal:user:));
  if (method) g_rebuild = (Rebuild)method_setImplementation(method, (void*)rebuild);
}