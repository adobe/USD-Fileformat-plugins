# usd-plugin-utils

These utilities for the USD file format plugins define the following:

1. Simple data structures that hold USD data.
2. Functions that read/write said data from/to the USD layer.
3. A custom package resolver interface.
4. Geometry, material and image utilities (filesystem read/write, phong->PBR, caching).
5. Test utilities.

A given file format plugin needs only define 2 things:

1. The file format native reader/writer (possibly implemented by a third party library).
2. Functions that translate between USD data and the file format's own data.
3. Implement the custom package resolver interface to read texture data from the origin file.


Import example:
```
bool UsdObjFileFormat::Read(
    SdfLayer* layer,
    const std::string& resolvedPath,
    bool metadataOnly
) const {
    Obj obj;
    UsdData usd;
    readObj(obj, resolvedPath);
    ImportObjOptions options;
    importObj(options, obj, usd);
    WriteLayerOptions layerOptions;
    writeLayer(layerOptions, usd, layer, sourceFileType, debugTag);
    return true;
}
```

Export example:
```
bool UsdObjFileFormat::WriteToFile(
    const SdfLayer& layer,
    const std::string& filename,
    const std::string& comment,
    const FileFormatArguments& args
) const {
    Obj obj;
    UsdData usd;
    ReadLayerOptions layerOptions;
    readLayer(layerOptions, layer, usd, debugTag);
    ExportOptions options;
    exportObj(options, usd, obj);
    writeObj(obj, filename, false);
    return true;
}
```

## UV transform conventions

`Input::uvRotation`, `uvScale` and `uvTranslation` follow `UsdTransform2d`. Each format maps the
mesh coordinate `uv` to the texture lookup `tc` differently:

| Form | Mapping | Rotation | Origin |
|---|---|---|---|
| `UsdTransform2d` | `tc = t + R(r)·S(s)·uv` | counter-clockwise, degrees | lower left |
| MaterialX `place2d` (default `operationorder`) | `tc = rotate2d(uv / scale, rotate) - offset` | `rotate2d` turns clockwise, degrees | lower left |
| glTF `KHR_texture_transform` | `tc = offset + Rk(a)·S(s)·uv`, `Rk(a) = [[cos a, sin a], [-sin a, cos a]]` | radians | upper left |
| FBX texture, as Maya interprets it | `tc = T + S(s)·R(a)·uv` | counter-clockwise, degrees | lower left |

- **`place2d`:** the OpenPBR writer authors `scale = 1/s`, `rotate = -r` and `offset = -t`, and
  the reader inverts them.
- **glTF:** the mesh import flips V (`st = (u, 1 - v)`), so the equivalent `UsdTransform2d` keeps
  the rotation and scale and uses translation `(tx + sy·sin a, 1 - ty - sy·cos a)`. The export
  applies the inverse. The rotation direction follows the Khronos reference viewer and the
  `TextureTransformTest` sample, which disagree with the GLSL snippet in the extension README.
- **FBX:** the FBX SDK documentation doesn't define how texture properties combine; the plugin
  follows Maya (see the [FBX README](../fbx/README.md)). `S·R` equals an `R·S` only for uniform
  scales or rotations by multiples of 90 degrees. Otherwise `decomposeUvTransform()` picks the
  nearest rotation and scale: rotation `atan2(m10, m00)` and scale `(|c0|, det(m) / |c0|)`, with
  `c0` the first column of the linear part `m`; the translation is kept. It drops the shear
  `(c0 · c1) / |c0|`; the export does the same with the transposed transform.
- **OBJ:** MTL `-o` and `-s` already match `t + S·uv`.
