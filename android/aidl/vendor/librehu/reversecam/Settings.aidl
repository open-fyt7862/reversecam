// reverse-service.md §7. Frozen as V1 (aidl_api/vendor.librehu.reversecam/1): never edit a frozen type; add a V2.

package vendor.librehu.reversecam;

/** User display preferences only (K3): nothing here selects the trigger line, polarity or source. */
@VintfStability
parcelable Settings {
    boolean mirror;
    /** 0, 90, 180 or 270. */
    int rotation;
    /** "none", "bob" or "weave". */
    String deinterlace;
    /** "fit" or "fill". */
    String fit;
}
