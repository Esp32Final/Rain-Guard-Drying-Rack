"""Login limit and password reset (no email needed: buyers prove ownership with their pairing code)."""
from django import forms
from django.conf import settings
from django.contrib.auth import get_user_model
from django.contrib.auth.forms import AuthenticationForm
from django.contrib.auth.password_validation import validate_password
from django.core.cache import cache
from django.shortcuts import redirect, render

MAX_TRIES = 5
LOCK_SECONDS = 15 * 60
LOCKED = "Too many wrong tries. Please wait 15 minutes."


def client_ip(request):
    # PythonAnywhere puts the visitor's address in X-Real-IP; only trust it when live.
    if not settings.DEBUG and request.META.get("HTTP_X_REAL_IP"):
        return request.META["HTTP_X_REAL_IP"]
    return request.META.get("REMOTE_ADDR", "")


def fail_key(kind, request, username):
    return f"{kind}:{client_ip(request)}:{username[:150]}".replace(" ", "_")


class LimitedAuthForm(AuthenticationForm):
    error_messages = {**AuthenticationForm.error_messages, "invalid_login": "Wrong username or password."}

    def clean(self):
        key = fail_key("login", self.request, self.cleaned_data.get("username") or "")
        tries = cache.get(key, 0)
        if tries >= MAX_TRIES:
            raise forms.ValidationError(LOCKED)
        try:
            data = super().clean()
        except forms.ValidationError:
            cache.set(key, tries + 1, LOCK_SECONDS)
            raise
        cache.delete(key)
        return data


class CodeResetForm(forms.Form):
    username = forms.CharField(max_length=150)
    code = forms.CharField(max_length=20)
    password1 = forms.CharField(widget=forms.PasswordInput, strip=False)
    password2 = forms.CharField(widget=forms.PasswordInput, strip=False)

    def __init__(self, request, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.request = request
        self.user = None

    def clean(self):
        data = super().clean()
        if self.errors:
            return data
        key = fail_key("reset", self.request, data["username"])
        tries = cache.get(key, 0)
        if tries >= MAX_TRIES:
            raise forms.ValidationError(LOCKED)

        raw = "".join(ch for ch in data["code"].upper() if ch.isalnum())
        code = f"{raw[:4]}-{raw[4:]}" if len(raw) == 8 else ""
        user = get_user_model().objects.filter(username=data["username"], is_active=True).first()
        profile = getattr(user, "profile", None)
        is_consumer = bool(user) and not user.is_superuser and getattr(profile, "role", "consumer") != "admin"
        if not (code and is_consumer and user.devices.filter(claim_code=code).exists()):
            cache.set(key, tries + 1, LOCK_SECONDS)
            raise forms.ValidationError("That username and pairing code do not match. Ask the admin for help.")
        if data["password1"] != data["password2"]:
            raise forms.ValidationError("The two passwords do not match.")
        validate_password(data["password1"], user)
        self.user = user
        return data

    def save(self):
        self.user.set_password(self.cleaned_data["password1"])
        self.user.save(update_fields=["password"])
        cache.delete(fail_key("login", self.request, self.user.get_username()))


def reset_password(request):
    form = CodeResetForm(request, request.POST or None)
    if request.method == "POST" and form.is_valid():
        form.save()
        return redirect("/login/?reset=1")
    return render(request, "registration/reset.html", {"form": form})
