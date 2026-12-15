import json
from functools import wraps

from django.contrib.auth import get_user_model, login, update_session_auth_hash
from django.contrib.auth.validators import UnicodeUsernameValidator
from django.contrib.auth.forms import UserCreationForm
from django.shortcuts import redirect
from django.contrib.auth.password_validation import validate_password
from django.core.exceptions import ValidationError
from django.core.cache import cache
from django.db import transaction
from django.http import JsonResponse
from django.shortcuts import get_object_or_404, render
from django.utils import timezone
from django.contrib.auth.decorators import login_required
from django.views.decorators.csrf import csrf_exempt, ensure_csrf_cookie
from django.views.decorators.http import require_GET, require_http_methods, require_POST

from .models import ActivityLog, Device, UserProfile, is_admin, new_api_key, role_of

User = get_user_model()


# ---------- helpers ----------

def api_login_required(view):
    """Like login_required, but answers JSON 401 instead of redirecting."""
    @wraps(view)
    def wrapper(request, *args, **kwargs):
        if not request.user.is_authenticated:
            return JsonResponse({"error": "login required"}, status=401)
        return view(request, *args, **kwargs)
    return wrapper


def api_admin_required(view):
    """Admins only. Consumers get JSON 403 (the website also hides these buttons)."""
    @wraps(view)
    def wrapper(request, *args, **kwargs):
        if not request.user.is_authenticated:
            return JsonResponse({"error": "login required"}, status=401)
        if not is_admin(request.user):
            return JsonResponse({"error": "Only an admin can do this."}, status=403)
        return view(request, *args, **kwargs)
    return wrapper


def visible_devices(user):
    """Admins see every device. Everyone else sees only the devices they own."""
    if is_admin(user):
        return Device.objects.all()
    return Device.objects.filter(owner=user)


def device_or_404(request, pk):
    return get_object_or_404(visible_devices(request.user), pk=pk)


def read_json(request):
    try:
        data = json.loads(request.body or b"{}")
        return data if isinstance(data, dict) else None
    except (ValueError, UnicodeDecodeError):
        return None


def clamp(value, lo, hi, default):
    try:
        v = int(value)
    except (TypeError, ValueError):
        return default
    return max(lo, min(hi, v))


def text(data, key, limit):
    return str(data.get(key) or "").strip()[:limit]


REASONS = {
    "rain": "Rain detected.",
    "dark": "It is dark.",
    "clear": "Dry and bright.",
    "manual": "Manual command.",
}


def why(d, reported=None):
    """Plain-words reason for the cover's move (for the activity log).

    The ESP32 reports the reason it actually acted on. Re-deriving it from the
    sensor values at sync time was wrong: the readings change while the servo
    is still moving, so the log said things like "Cover opened. It is dark."
    The sensor-based guess below is only a fallback for old firmware.
    """
    if reported in REASONS:
        return REASONS[reported]
    if d.manual:
        return "Manual command."
    if d.rain is not None and (d.rain > d.rain_th if d.wet_high else d.rain < d.rain_th):
        return "Rain detected."
    if d.light is not None and d.light < d.dark_th:
        return "It is dark."
    return "Dry and bright."


# ---------- website pages ----------

def landing(request):
    """Public landing page (no login needed)."""
    return render(request, "landing.html")


@login_required
@ensure_csrf_cookie
def index(request):
    return render(request, "index.html", {"role": role_of(request.user)})


# ---------- API used by the website (needs login) ----------

@api_login_required
@require_http_methods(["GET", "POST"])
def devices_collection(request):
    admin = is_admin(request.user)
    if request.method == "GET":
        rows = visible_devices(request.user).select_related("owner")
        return JsonResponse({"devices": [d.to_dict(with_key=admin) for d in rows]})

    if not admin:
        return JsonResponse({"error": "Only an admin can add devices. Use Link my device with your pairing code."}, status=403)
    data = read_json(request)
    if data is None:
        return JsonResponse({"error": "invalid JSON"}, status=400)
    name = text(data, "name", 60)
    if not name:
        return JsonResponse({"error": "Please enter a device name."}, status=400)
    device = Device.objects.create(
        name=name,
        location=text(data, "location", 60),
        device_id=text(data, "deviceId", 40),
        notes=text(data, "notes", 200),
    )
    device.log("Device added. Waiting for it to connect.")
    return JsonResponse(device.to_dict(), status=201)


@api_admin_required
@require_http_methods(["PUT", "PATCH", "DELETE"])
def device_detail(request, pk):
    device = device_or_404(request, pk)

    if request.method == "DELETE":
        device.delete()
        return JsonResponse({"deleted": True})

    data = read_json(request)
    if data is None:
        return JsonResponse({"error": "invalid JSON"}, status=400)
    name = text(data, "name", 60)
    if not name:
        return JsonResponse({"error": "Please enter a device name."}, status=400)
    device.name = name
    device.location = text(data, "location", 60)
    device.device_id = text(data, "deviceId", 40)
    device.notes = text(data, "notes", 200)
    device.save()
    return JsonResponse(device.to_dict())


@api_login_required
@require_POST
def device_command(request, pk):
    """Website asks the cover to open / close / go back to auto."""
    device = device_or_404(request, pk)
    data = read_json(request)
    cmd = (data or {}).get("command")
    if cmd not in ("open", "closed", "auto"):
        return JsonResponse({"error": "command must be open, closed or auto"}, status=400)
    device.pending_command = cmd
    device.command_at = timezone.now()
    device.save(update_fields=["pending_command", "command_at", "updated_at"])
    device.log({"open": "Open cover requested from the website.",
                "closed": "Close cover requested from the website.",
                "auto": "Auto mode requested from the website."}[cmd])
    return JsonResponse(device.to_dict(with_key=is_admin(request.user)))


@api_login_required
@require_GET
def device_log(request, pk):
    device = device_or_404(request, pk)
    items = [{"time": e.created_at.isoformat(), "message": e.message} for e in device.logs.all()[:20]]
    return JsonResponse({"log": items})


@api_admin_required
@require_POST
def device_new_key(request, pk):
    """Replace the device's API key. The old key stops working immediately."""
    device = device_or_404(request, pk)
    device.api_key = new_api_key()
    device.save(update_fields=["api_key", "updated_at"])
    device.log("API key changed. Update the key in the ESP32 code.")
    return JsonResponse(device.to_dict())


@api_login_required
@require_POST
def device_claim(request):
    """A buyer links a rack to their own account with the pairing code from the product."""
    fails_key = f"claimfail:{request.user.pk}"
    if cache.get(fails_key, 0) >= 8:
        return JsonResponse({"error": "Too many wrong codes. Please try again in an hour."}, status=429)
    data = read_json(request) or {}
    raw = "".join(ch for ch in str(data.get("code") or "").upper() if ch.isalnum())
    code = raw[:4] + "-" + raw[4:] if len(raw) == 8 else ""
    device = Device.objects.filter(claim_code=code).first() if code else None
    if device is None or (device.owner_id and device.owner_id != request.user.pk):
        cache.set(fails_key, cache.get(fails_key, 0) + 1, 3600)
        return JsonResponse({"error": "That code was not found, or it is already linked to another account. Check the code on your product."}, status=400)
    if device.owner_id != request.user.pk:
        device.owner = request.user
        device.save(update_fields=["owner", "updated_at"])
        device.log(f"Linked to {request.user.get_username()}'s account.")
    return JsonResponse(device.to_dict(with_key=False))


@api_admin_required
@require_POST
def device_release(request, pk):
    """Admin: unlink a rack from its owner so a new buyer can link it with the same code."""
    device = get_object_or_404(Device, pk=pk)
    device.owner = None
    device.save(update_fields=["owner", "updated_at"])
    device.log("Unlinked from its owner.")
    return JsonResponse(device.to_dict())


@api_login_required
@require_GET
def activity_all(request):
    """Newest activity from every device (Recent Activity page)."""
    rows = ActivityLog.objects.select_related("device").filter(device__in=visible_devices(request.user))[:60]
    return JsonResponse({"log": [
        {"time": e.created_at.isoformat(), "message": e.message,
         "deviceId": e.device_id, "device": e.device.name} for e in rows
    ]})


# ---------- user accounts and roles (admin only) ----------

def user_dict(u):
    return {"id": u.pk, "username": u.get_username(), "role": role_of(u),
            "superuser": u.is_superuser, "you": False, "devices": u.devices.count(), "active": u.is_active,
            "racks": [{"id": d.pk, "name": d.name, "code": d.claim_code} for d in u.devices.all()]}


def set_role(user, role):
    UserProfile.objects.update_or_create(user=user, defaults={"role": role})


def other_admins(exclude_pk):
    """How many admins would be left if the user with this pk stopped being one."""
    return sum(1 for u in User.objects.exclude(pk=exclude_pk) if role_of(u) == UserProfile.ADMIN and u.is_active)


@api_admin_required
@require_http_methods(["GET", "POST"])
def users_collection(request):
    if request.method == "GET":
        rows = []
        for u in User.objects.order_by("username"):
            d = user_dict(u)
            d["you"] = u.pk == request.user.pk
            rows.append(d)
        return JsonResponse({"users": rows})

    data = read_json(request)
    if data is None:
        return JsonResponse({"error": "invalid JSON"}, status=400)
    username = text(data, "username", 150)
    password = str(data.get("password") or "")
    role = data.get("role")
    if not username:
        return JsonResponse({"error": "Please enter a username."}, status=400)
    if role not in (UserProfile.ADMIN, UserProfile.CONSUMER):
        return JsonResponse({"error": "Role must be admin or consumer."}, status=400)
    if User.objects.filter(username__iexact=username).exists():
        return JsonResponse({"error": "That username is already taken."}, status=400)
    try:
        validate_password(password)
    except ValidationError as e:
        return JsonResponse({"error": " ".join(e.messages)}, status=400)
    with transaction.atomic():
        user = User.objects.create_user(username=username, password=password)
        set_role(user, role)
    return JsonResponse(user_dict(user), status=201)


@api_admin_required
@require_http_methods(["PATCH", "PUT", "DELETE"])
def user_detail(request, pk):
    user = get_object_or_404(User, pk=pk)
    me = user.pk == request.user.pk

    if request.method == "DELETE":
        if me:
            return JsonResponse({"error": "You cannot delete your own account."}, status=400)
        if role_of(user) == UserProfile.ADMIN and other_admins(user.pk) == 0:
            return JsonResponse({"error": "You cannot delete the last admin."}, status=400)
        user.delete()
        return JsonResponse({"deleted": True})

    data = read_json(request)
    if data is None:
        return JsonResponse({"error": "invalid JSON"}, status=400)
    role = data.get("role")
    password = str(data.get("password") or "")
    if role is not None:
        if role not in (UserProfile.ADMIN, UserProfile.CONSUMER):
            return JsonResponse({"error": "Role must be admin or consumer."}, status=400)
        if user.is_superuser and role != UserProfile.ADMIN:
            return JsonResponse({"error": "A superuser is always an admin."}, status=400)
        if role != role_of(user) and role != UserProfile.ADMIN and other_admins(user.pk) == 0:
            return JsonResponse({"error": "There must be at least one admin."}, status=400)
    username = data.get("username")
    if username is not None:
        username = str(username).strip()
        try:
            if len(username) > 150:
                raise ValidationError("That username is too long.")
            UnicodeUsernameValidator()(username)
        except ValidationError as e:
            return JsonResponse({"error": " ".join(e.messages)}, status=400)
        if User.objects.filter(username__iexact=username).exclude(pk=user.pk).exists():
            return JsonResponse({"error": "That username is already taken."}, status=400)
    active = data.get("active")
    if active is False:
        if me:
            return JsonResponse({"error": "You cannot turn off your own account."}, status=400)
        if role_of(user) == UserProfile.ADMIN and other_admins(user.pk) == 0:
            return JsonResponse({"error": "You cannot turn off the last admin."}, status=400)
    rack = code = None
    raw = "".join(ch for ch in str(data.get("pairingCode") or "").upper() if ch.isalnum())
    if raw:
        if len(raw) != 8 or not raw.isascii():
            return JsonResponse({"error": "A pairing code is 8 letters or numbers, like RAIN-2026."}, status=400)
        code = raw[:4] + "-" + raw[4:]
        rack = Device.objects.filter(claim_code=code).first()
        if rack and rack.owner_id and rack.owner_id != user.pk:
            return JsonResponse({"error": "That code belongs to another user's rack. Unlink it there first."}, status=400)
    if password:
        try:
            validate_password(password, user)
        except ValidationError as e:
            return JsonResponse({"error": " ".join(e.messages)}, status=400)
    with transaction.atomic():
        if username is not None and username != user.get_username():
            user.username = username
            user.save(update_fields=["username"])
        if active is not None:
            user.is_active = bool(active)
            user.save(update_fields=["is_active"])
        if code:
            if rack is None:
                rack = Device.objects.create(name=f"{user.get_username()}'s rack"[:60], claim_code=code, owner=user)
                rack.log("Added from the Users page. Waiting for it to connect.")
            elif rack.owner_id != user.pk:
                rack.owner = user
                rack.save(update_fields=["owner", "updated_at"])
                rack.log(f"Linked to {user.get_username()}'s account by an admin.")
        if role is not None:
            set_role(user, role)
        if password:
            user.set_password(password)
            user.save(update_fields=["password"])
            if me:
                update_session_auth_hash(request, user)
    d = user_dict(user)
    d["you"] = me
    return JsonResponse(d)


# ---------- API used by the ESP32 (needs its API key, not a login) ----------

@csrf_exempt
@require_POST
def esp_sync(request):
    """ESP32 posts its readings and gets back any command waiting for it."""
    key = request.headers.get("X-API-Key", "")
    device = Device.objects.filter(api_key=key).first() if key else None
    if device is None:
        return JsonResponse({"error": "bad api key"}, status=401)

    data = read_json(request)
    if data is None:
        return JsonResponse({"error": "invalid JSON"}, status=400)

    old_cover, old_manual, old_seen, was_online = device.cover, device.manual, device.last_seen, device.is_online
    old_battery = device.battery

    device.rain = clamp(data.get("rain"), 0, 4095, device.rain)
    device.light = clamp(data.get("light"), 0, 4095, device.light)
    device.rain_th = clamp(data.get("rainTh"), 0, 4095, device.rain_th)
    device.dark_th = clamp(data.get("darkTh"), 0, 4095, device.dark_th)
    device.open_angle = clamp(data.get("openA"), 0, 180, device.open_angle)
    device.closed_angle = clamp(data.get("closedA"), 0, 180, device.closed_angle)
    device.wet_high = bool(data.get("wetHigh", device.wet_high))
    device.manual = bool(data.get("manual", device.manual))
    device.manual_left = clamp(data.get("manualLeft"), 0, 3600, 0) if device.manual else 0
    device.buzzing = bool(data.get("buzzing", device.buzzing))
    if data.get("cover") in ("open", "closed"):
        device.cover = data["cover"]
    # Battery: the ESP32 sends -1 when no battery is wired (running from USB).
    if "battery" in data:
        pct = clamp(data.get("battery"), -1, 100, -1)
        device.battery = None if pct < 0 else pct
        device.battery_mv = None if pct < 0 else clamp(data.get("batteryMv"), 0, 6000, None)
    device.last_seen = timezone.now()
    device.save(update_fields=[
        "rain", "light", "rain_th", "dark_th", "open_angle", "closed_angle",
        "wet_high", "manual", "manual_left", "buzzing", "cover", "battery", "battery_mv",
        "last_seen", "updated_at",
    ])

    if old_seen is None:
        device.log("Device connected for the first time.")
    elif not was_online:
        device.log("Device is back online.")
    if old_seen is not None and device.cover != old_cover:
        device.log(("Cover closed. " if device.cover == "closed" else "Cover opened. ") + why(device, data.get("reason")))
    if old_manual and not device.manual:
        device.log("Back to auto mode.")
    LOW = 20
    if device.battery is not None and device.battery < LOW and (old_battery is None or old_battery >= LOW):
        device.log(f"Battery low ({device.battery}%). Charge it soon.")

    # Hand over a waiting command once (ignore ones that went stale while offline).
    cmd = device.pending_command
    fresh = device.command_at and timezone.now() - device.command_at < Device.COMMAND_TTL
    if cmd:
        Device.objects.filter(pk=device.pk, pending_command=cmd).update(pending_command="")
    return JsonResponse({"command": cmd if (cmd and fresh) else None})


# ---------- public sign-up (new accounts are always consumers) ----------

def signup(request):
    if request.user.is_authenticated:
        return redirect("index")
    form = UserCreationForm(request.POST or None)
    if request.method == "POST" and form.is_valid():
        user = form.save()
        set_role(user, UserProfile.CONSUMER)
        login(request, user)
        return redirect("index")
    return render(request, "registration/signup.html", {"form": form})
