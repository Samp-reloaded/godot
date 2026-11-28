#pragma warning disable CA1707 // Identifiers should not contain underscores
#pragma warning disable IDE1006 // Naming rule violation
// ReSharper disable InconsistentNaming

using System;
using System.Runtime.InteropServices;

namespace Godot.NativeInterop
{
    public static partial class NativeFuncs
    {
        internal static unsafe int IntersectRayBatchCompactInto(GodotObject state, GodotObject parameters,
            scoped ReadOnlySpan<Vector3> endpoints, int rayCount, scoped Span<byte> destination)
        {
            ArgumentNullException.ThrowIfNull(parameters);
            if (rayCount is < 1 or > 64)
                throw new ArgumentOutOfRangeException(nameof(rayCount));

            // Matches the same-process packed ray result in PhysicsDirectSpaceState3D.
            int hitBytes = 2 * sizeof(Vector3) + 2 * sizeof(ulong) + 2 * sizeof(int);
            int endpointCount = rayCount * 2;
            int requiredOutput = sizeof(ulong) + rayCount * hitBytes;
            if (endpoints.Length < endpointCount)
                throw new ArgumentException("Each ray requires two endpoints.", nameof(endpoints));
            if (destination.Length < requiredOutput)
                throw new ArgumentException("The destination must have room for all possible hits.", nameof(destination));

            endpoints = endpoints[..endpointCount];
            destination = destination[..requiredOutput];
            if (MemoryMarshal.AsBytes(endpoints).Overlaps(destination))
                throw new ArgumentException("The endpoint and output buffers must not overlap.", nameof(destination));

            IntPtr statePtr = GodotObject.GetPtr(state);
            IntPtr parametersPtr = GodotObject.GetPtr(parameters);
            int written;
            fixed (Vector3* input = endpoints)
            fixed (byte* output = destination)
            {
                written = godotsharp_physics_intersect_ray_batch_compact_into(statePtr, parametersPtr,
                    input, endpointCount, rayCount, output, requiredOutput);
            }
            GC.KeepAlive(parameters);
            GC.KeepAlive(state);
            return written;
        }

        internal static unsafe int GetContactSamplesCompactInto(GodotObject state, scoped Span<byte> destination)
        {
            int count;
            fixed (byte* output = destination)
            {
                count = godotsharp_physics_get_contact_samples_compact_into(state.NativeInstance, output, destination.Length);
            }
            GC.KeepAlive(state);
            return count;
        }

        internal static unsafe bool ApplyForcesBatchFromSpan(GodotObject state, scoped ReadOnlySpan<Vector3> forcePositionPairs, int count)
        {
            int accepted;
            fixed (Vector3* pairs = forcePositionPairs)
            {
                accepted = godotsharp_physics_apply_forces_batch_from_span(state.NativeInstance, pairs, forcePositionPairs.Length, count);
            }
            GC.KeepAlive(state);
            return accepted != 0;
        }

        internal static unsafe int UpdateSphereChildPositionsInto(GodotObject owner, scoped ReadOnlySpan<ulong> childInstanceIds,
            scoped ReadOnlySpan<Vector3> localPositions, scoped Span<Basis> worldBases, scoped Span<float> sphereRadii)
        {
            int count = childInstanceIds.Length;
            if (localPositions.Length != count || worldBases.Length != count || sphereRadii.Length != count)
                return -1;
            if (count == 0)
                return 0;

            var childrenBytes = MemoryMarshal.AsBytes(childInstanceIds);
            var positionBytes = MemoryMarshal.AsBytes(localPositions);
            var basisBytes = MemoryMarshal.AsBytes(worldBases);
            var radiusBytes = MemoryMarshal.AsBytes(sphereRadii);
            if (childrenBytes.Overlaps(basisBytes) || childrenBytes.Overlaps(radiusBytes)
                || positionBytes.Overlaps(basisBytes) || positionBytes.Overlaps(radiusBytes)
                || basisBytes.Overlaps(radiusBytes))
                return -1;

            IntPtr ownerPtr = GodotObject.GetPtr(owner);
            int changed;
            fixed (ulong* children = childInstanceIds)
            fixed (Vector3* positions = localPositions)
            fixed (Basis* bases = worldBases)
            fixed (float* radii = sphereRadii)
            {
                changed = godotsharp_collision_object_update_sphere_children_into(ownerPtr, children, positions, bases, radii, count);
            }
            GC.KeepAlive(owner);
            return changed;
        }

        public static godot_variant godotsharp_variant_new_copy(scoped in godot_variant src)
        {
            switch (src.Type)
            {
                case Variant.Type.Nil:
                    return default;
                case Variant.Type.Bool:
                    return new godot_variant() { Bool = src.Bool, Type = Variant.Type.Bool };
                case Variant.Type.Int:
                    return new godot_variant() { Int = src.Int, Type = Variant.Type.Int };
                case Variant.Type.Float:
                    return new godot_variant() { Float = src.Float, Type = Variant.Type.Float };
                case Variant.Type.Vector2:
                    return new godot_variant() { Vector2 = src.Vector2, Type = Variant.Type.Vector2 };
                case Variant.Type.Vector2I:
                    return new godot_variant() { Vector2I = src.Vector2I, Type = Variant.Type.Vector2I };
                case Variant.Type.Rect2:
                    return new godot_variant() { Rect2 = src.Rect2, Type = Variant.Type.Rect2 };
                case Variant.Type.Rect2I:
                    return new godot_variant() { Rect2I = src.Rect2I, Type = Variant.Type.Rect2I };
                case Variant.Type.Vector3:
                    return new godot_variant() { Vector3 = src.Vector3, Type = Variant.Type.Vector3 };
                case Variant.Type.Vector3I:
                    return new godot_variant() { Vector3I = src.Vector3I, Type = Variant.Type.Vector3I };
                case Variant.Type.Vector4:
                    return new godot_variant() { Vector4 = src.Vector4, Type = Variant.Type.Vector4 };
                case Variant.Type.Vector4I:
                    return new godot_variant() { Vector4I = src.Vector4I, Type = Variant.Type.Vector4I };
                case Variant.Type.Plane:
                    return new godot_variant() { Plane = src.Plane, Type = Variant.Type.Plane };
                case Variant.Type.Quaternion:
                    return new godot_variant() { Quaternion = src.Quaternion, Type = Variant.Type.Quaternion };
                case Variant.Type.Color:
                    return new godot_variant() { Color = src.Color, Type = Variant.Type.Color };
                case Variant.Type.Rid:
                    return new godot_variant() { Rid = src.Rid, Type = Variant.Type.Rid };
            }

            godotsharp_variant_new_copy(out godot_variant ret, src);
            return ret;
        }

        public static godot_string_name godotsharp_string_name_new_copy(scoped in godot_string_name src)
        {
            if (src.IsEmpty)
                return default;
            godotsharp_string_name_new_copy(out godot_string_name ret, src);
            return ret;
        }

        public static godot_node_path godotsharp_node_path_new_copy(scoped in godot_node_path src)
        {
            if (src.IsEmpty)
                return default;
            godotsharp_node_path_new_copy(out godot_node_path ret, src);
            return ret;
        }

        public static godot_array godotsharp_array_new()
        {
            godotsharp_array_new(out godot_array ret);
            return ret;
        }

        public static godot_array godotsharp_array_new_copy(scoped in godot_array src)
        {
            godotsharp_array_new_copy(out godot_array ret, src);
            return ret;
        }

        public static godot_dictionary godotsharp_dictionary_new()
        {
            godotsharp_dictionary_new(out godot_dictionary ret);
            return ret;
        }

        public static godot_dictionary godotsharp_dictionary_new_copy(scoped in godot_dictionary src)
        {
            godotsharp_dictionary_new_copy(out godot_dictionary ret, src);
            return ret;
        }

        public static godot_string_name godotsharp_string_name_new_from_string(string name)
        {
            using godot_string src = Marshaling.ConvertStringToNative(name);
            godotsharp_string_name_new_from_string(out godot_string_name ret, src);
            return ret;
        }

        public static godot_node_path godotsharp_node_path_new_from_string(string name)
        {
            using godot_string src = Marshaling.ConvertStringToNative(name);
            godotsharp_node_path_new_from_string(out godot_node_path ret, src);
            return ret;
        }
    }
}
