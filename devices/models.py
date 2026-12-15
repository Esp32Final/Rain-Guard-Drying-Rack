import secrets
from datetime import timedelta

from django.conf import settings
from django.db import models
from django.utils import timezone


def new_api_key():
    return secrets.token_urlsafe(24)


CLAIM_ALPHABET = "ABCDEFGHJKMNPQRSTUVWXYZ23456789"   # no 0/O/1/I so it is easy to read off a sticker


def new_claim_code():
    """Pairing code the buyer types to link a rack to their account, like K7QM-4XD9."""
    while True:
        raw = "".join(secrets.choice(CLAIM_ALPHABET) for _ in range(8))
        code = raw[:4] + "-" + raw[4:]
        if not Device.objects.filter(claim_code=code).exists():
            return code


class Device(models.Model):
    COVER_CHOICES = [("open", "Open"), ("closed", "Closed")]
    ONLINE_WINDOW = timedelta(seconds=20)     # device counts as online if seen this recently
    COMMAND_TTL = timedelta(minutes=5)        # a queued command expires after this

    # Set from the website
    owner = models.ForeignKey(settings.AUTH_USER_MODEL, null=True, blank=True,
                              related_name="devices", on_delete=models.SET_NULL)
    name = models.CharField(max_length=60)
    location = models.CharField(max_length=60, blank=True)
    device_id = models.CharField(max_length=40, blank=True)
    notes = models.CharField(max_length=200, blank=True)
    api_key = models.CharField(max_length=64, unique=True, default=new_api_key, editable=False)
    claim_code = models.CharField(max_length=12, blank=True, default="", db_index=True)

    # Reported by the ESP32
    rain = models.IntegerField(null=True, blank=True)
    light = models.IntegerField(null=True, blank=True)
    rain_th = models.IntegerField(default=2500)
    dark_th = models.IntegerField(default=800)
    wet_high = models.BooleanField(default=False)
    open_angle = models.IntegerField(default=0)
    closed_angle = models.IntegerField(default=110)
    cover = models.CharField(max_length=6, choices=COVER_CHOICES, default="open")
    manual = models.BooleanField(default=False)
    buzzing = models.BooleanField(default=False)
    manual_left = models.IntegerField(default=0)   # seconds until manual mode ends
    battery = models.IntegerField(null=True, blank=True)     # percent, null = no battery fitted (USB power)
    battery_mv = models.IntegerField(null=True, blank=True)  # battery voltage in millivolts
    last_seen = models.DateTimeField(null=True, blank=True)

    # Website -> ESP32 (delivered on the ESP32's next check-in)
    pending_command = models.CharField(max_length=10, blank=True)  # open | closed | auto
    command_at = models.DateTimeField(null=True, blank=True)

    created_at = models.DateTimeField(auto_now_add=True)
    updated_at = models.DateTimeField(auto_now=True)

    class Meta:
        ordering = ["name"]

    def __str__(self):
        return self.name

    def save(self, *args, **kwargs):
        if not self.claim_code:
            self.claim_code = new_claim_code()
            if kwargs.get("update_fields") is not None:
                kwargs["update_fields"] = list(kwargs["update_fields"]) + ["claim_code"]
        super().save(*args, **kwargs)

    def log(self, message):
        """Add an activity entry and keep only the newest 50."""
        ActivityLog.objects.create(device=self, message=message[:160])
        keep = list(self.logs.values_list("pk", flat=True)[:50])
        self.logs.exclude(pk__in=keep).delete()

    @property
    def is_online(self):
        return bool(self.last_seen and timezone.now() - self.last_seen < self.ONLINE_WINDOW)

    def to_dict(self, with_key=True):
        """with_key=False hides the API key (used for the consumer role)."""
        data = {
            "id": self.pk,
            "name": self.name,
            "location": self.location,
            "deviceId": self.device_id,
            "notes": self.notes,
            "rain": self.rain,
            "light": self.light,
            "rainTh": self.rain_th,
            "darkTh": self.dark_th,
            "wetHigh": self.wet_high,
            "openA": self.open_angle,
            "closedA": self.closed_angle,
            "cover": self.cover,
            "manual": self.manual,
            "buzzing": self.buzzing,
            "manualLeft": self.manual_left,
            "battery": self.battery,
            "batteryMv": self.battery_mv,
            "online": self.is_online,
            "seen": self.last_seen is not None,
            "lastSeen": self.last_seen.isoformat() if self.last_seen else None,
            "pending": self.pending_command,
        }
        if with_key:   # admin view only
            data["apiKey"] = self.api_key
            data["claimCode"] = self.claim_code
            data["owner"] = self.owner.get_username() if self.owner_id else None
        return data


class ActivityLog(models.Model):
    device = models.ForeignKey(Device, related_name="logs", on_delete=models.CASCADE)
    message = models.CharField(max_length=160)
    created_at = models.DateTimeField(auto_now_add=True)

    class Meta:
        ordering = ["-created_at", "-id"]

    def __str__(self):
        return f"{self.device.name}: {self.message}"


class UserProfile(models.Model):
    """Role of a website user. Superusers are always admins."""
    ADMIN = "admin"
    CONSUMER = "consumer"
    ROLE_CHOICES = [(ADMIN, "Admin"), (CONSUMER, "Consumer")]

    user = models.OneToOneField(settings.AUTH_USER_MODEL, related_name="profile", on_delete=models.CASCADE)
    role = models.CharField(max_length=10, choices=ROLE_CHOICES, default=CONSUMER)

    def __str__(self):
        return f"{self.user.get_username()} ({self.role})"


def role_of(user):
    """'admin' or 'consumer'. A superuser is always an admin; a user with no profile is a consumer."""
    if not user.is_authenticated:
        return None
    if user.is_superuser:
        return UserProfile.ADMIN
    profile = UserProfile.objects.filter(user=user).first()
    return profile.role if profile else UserProfile.CONSUMER


def is_admin(user):
    return role_of(user) == UserProfile.ADMIN
